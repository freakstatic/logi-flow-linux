
#include "logi/flow/cli/CliControl.hpp"

#include "logi/flow/cli/CliCommandOptions.hpp"
#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/CliControlProtocol.hpp"
#include "logi/flow/cli/CliUsage.hpp"
#include "logi/flow/cli/ControlClipboardPull.hpp"
#include "logi/flow/cli/LocalControlClient.hpp"
#include "logi/flow/cli/PeerState.hpp"
#include "logi/flow/cli/SocketUtil.hpp"

#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <iostream>
#include <optional>
#include <sstream>
#include <utility>
#include <vector>

namespace logi::flow::cli {

namespace {

std::optional<std::string> stdinToHex() {
    // Hex expansion doubles byte count; cap raw input so oversized piped stdin
    // fails fast instead of exhausting memory before the control line limit.
    constexpr std::size_t kMaxRawBytes = kMaxControlLineBytes / 2;
    std::string raw;
    std::array<char, 8192> chunk{};
    while (std::cin.read(chunk.data(), static_cast<std::streamsize>(chunk.size())) || std::cin.gcount() > 0) {
        const auto count = static_cast<std::size_t>(std::cin.gcount());
        if (count > kMaxRawBytes - raw.size())
            return std::nullopt;
        raw.append(chunk.data(), count);
        if (!std::cin)
            break;
    }
    return bytesToHex(raw);
}

bool hasControlDelimiter(std::string_view value) {
    return std::ranges::any_of(value, [](unsigned char c) { return std::isspace(c) || c == '\r' || c == '\n'; });
}

bool stdinHasPipeData() {
    return !isatty(STDIN_FILENO);
}

}  // namespace

bool queryControlStatus(const std::string& host, int port, Bytes* reply) {
    std::ostringstream ignored;
    LocalControlClient client(host, port, {.connectMs = 500, .readMs = 1000}, ignored);
    auto result = client.exchange("status\n");
    if (!result.complete())
        return false;
    if (reply)
        *reply = std::move(result.response);
    return true;
}

int commandStatus(const Args& args, std::ostream& out, std::ostream& err) {
    StatusOptions options;
    std::string optionError;
    if (!parseStatusOptions(args, &options, &optionError)) {
        err << optionError << "\n";
        return 2;
    }
    if (options.help) {
        static_cast<void>(usageForTopic("status", out));
        return 0;
    }

    if (!validIpOrAny(options.host)) {
        err << "invalid --host/--port\n";
        return 2;
    }

    bool first = true;
    do {
        Bytes response;
        if (!queryControlStatus(options.host, options.port, &response) || !startsWith(response, "ok")) {
            if (!options.watch) {
                err << "could not reach daemon control at " << options.host << ":" << options.port
                    << ". Start it with `logi-flow-cli daemon` or run `logi-flow-cli setup`.\n";
                return 1;
            }
            if (!first)
                out << "\n";
            out << "Daemon: unavailable at " << options.host << ":" << options.port << "\n";
        } else {
            if (!first && options.watch)
                out << "\n---\n";
            if (options.raw)
                out << response;
            else
                out << formatHumanStatus(response);
        }
        out.flush();
        first = false;
        if (!options.watch)
            break;
        sleepMs(options.intervalMs);
    } while (true);
    return 0;
}

int waitForAdvertiseCompletion(const std::string& host, int port, int timeoutMs, std::ostream& out,
                               const std::string& peerId, bool additive) {
    const auto start = Clock::now();
    auto target = peerId;
    while (elapsedMs(start) < timeoutMs) {
        Bytes status;
        if (queryControlStatus(host, port, &status)) {
            const auto fields = parseControlFields(status);
            if (additive && target.empty() && fields.contains("pairingPeerId"))
                target = fields.at("pairingPeerId");
            bool completed =
                !additive && target.empty() && fields.contains("connected") && fields.at("connected") == "1";
            for (const auto& [key, value] : fields) {
                if (!target.empty() && key.starts_with("peer") && key.ends_with(".id") && value == target) {
                    const auto prefix = key.substr(0, key.size() - 2);
                    completed = fields.contains(prefix + "paired") && fields.at(prefix + "paired") == "1" &&
                                fields.contains(prefix + "ready") && fields.at(prefix + "ready") == "1";
                }
            }
            if (completed) {
                out << "advertise completed: requested peer connected\n";
                return 0;
            }
        }
        const int remaining = timeoutMs - static_cast<int>(elapsedMs(start));
        sleepMs(std::min(250, std::max(1, remaining)));
    }
    if (additive) {
        out << "pairing did not reach ready state before the timeout\n";
        return 1;
    }
    return 0;
}

struct BuiltControlRequest {
    std::string request;
    int advertiseBlockMs = 0;
    int responseTimeoutMs = 3000;
};

std::optional<std::string> extractPeerRouting(Args& args, std::ostream& err) {
    std::string routing;
    for (const auto* name : {"peer-id", "connection", "request-id"}) {
        const std::string option = std::string("--") + name;
        const auto value = argValue(args, option);
        if (value.empty() && !hasArg(args, option) && !hasArg(args, option + "="))
            continue;
        bool valid = validPeerId(value);
        if (std::string_view(name) != "peer-id") {
            std::uint64_t number = 0;
            const auto parsed = std::from_chars(value.data(), value.data() + value.size(), number);
            valid = !value.empty() && parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size();
        }
        if (!valid) {
            err << "invalid " << option << "\n";
            return std::nullopt;
        }
        routing += " " + std::string(name) + "=" + value;
        for (std::size_t i = 0; i < args.size();) {
            if (args[i] == option) {
                args.erase(args.begin() + static_cast<std::ptrdiff_t>(i),
                           args.begin() + static_cast<std::ptrdiff_t>(std::min(i + 2, args.size())));
            } else if (args[i].starts_with(option + "=")) {
                args.erase(args.begin() + static_cast<std::ptrdiff_t>(i));
            } else {
                ++i;
            }
        }
    }
    return routing;
}

std::optional<BuiltControlRequest> buildAdvertiseControlRequest(const Args& args, std::ostream& err) {
    BuiltControlRequest built;
    if (hasArg(args, "stop")) {
        built.request = "advertise stop\n";
        return built;
    }
    std::string secondsValue = argValue(args, "--seconds");
    if (secondsValue.empty())
        secondsValue = argValue(args, "--duration");
    const std::string msValue = argValue(args, "--ms");
    const std::string peerValue = argValue(args, "--peer");
    bool ok = true;
    if (!msValue.empty()) {
        auto v = parseInt(msValue);
        ok = v.has_value();
        if (v)
            built.advertiseBlockMs = *v;
        built.request = "advertise ms=" + msValue;
    } else if (!secondsValue.empty()) {
        auto v = parseDouble(secondsValue);
        ok = v && *v > 0.0 && *v <= 600.0;
        if (ok)
            built.advertiseBlockMs = static_cast<int>(*v * 1000.0);
        built.request = "advertise seconds=" + secondsValue;
    } else {
        built.advertiseBlockMs = 30000;
        built.request = "advertise seconds=30";
    }
    if (!peerValue.empty()) {
        if (!validIpOrAny(peerValue)) {
            err << "invalid --peer address\n";
            return std::nullopt;
        }
        built.request += " peer=" + peerValue;
    }
    if (hasArg(args, "--pair"))
        built.request += " pair";
    if (hasArg(args, "--add"))
        built.request += " add";
    built.request += "\n";
    if (!ok || built.advertiseBlockMs <= 0 || built.advertiseBlockMs > 600000) {
        err << "invalid advertise duration; use --seconds/--ms up to 600s\n";
        return std::nullopt;
    }
    if (hasArg(args, "--no-block"))
        built.advertiseBlockMs = 0;
    return built;
}

std::optional<BuiltControlRequest> buildScanControlRequest(const Args& args, std::ostream& err) {
    std::string secondsValue = argValue(args, "--seconds");
    if (secondsValue.empty())
        secondsValue = argValue(args, "--duration");
    const std::string timeoutValue = argValue(args, "--timeout-ms");
    int scanMs = 3000;
    bool ok = true;
    BuiltControlRequest built{.request = "scan"};
    if (!timeoutValue.empty()) {
        auto v = parseInt(timeoutValue);
        ok = v.has_value();
        if (v)
            scanMs = *v;
        built.request += " timeout-ms=" + timeoutValue;
    } else if (!secondsValue.empty()) {
        auto v = parseDouble(secondsValue);
        ok = v && *v > 0.0 && *v <= 30.0;
        if (ok)
            scanMs = static_cast<int>(*v * 1000.0);
        built.request += " seconds=" + secondsValue;
    }
    if (!ok || scanMs <= 0 || scanMs > 30000) {
        err << "invalid scan duration; use --seconds/--timeout-ms up to 30s\n";
        return std::nullopt;
    }
    built.responseTimeoutMs = scanMs + 1500;
    if (hasArg(args, "--passive"))
        built.request += " passive";
    if (hasArg(args, "--debug"))
        built.request += " debug";
    built.request += "\n";
    return built;
}

std::optional<BuiltControlRequest> buildSwitchControlRequest(const Args& args, std::ostream& err) {
    const std::string directionValue = argValue(args, "--direction");
    const std::string posValue = argValue(args, "--pos");
    const std::string countValue = argValue(args, "--count");
    const std::string hidIndexValue = argValue(args, "--hid-index");
    const std::string hidTimeoutValue = argValue(args, "--hid-timeout-ms");
    std::uint32_t direction = 0;
    const auto pos = posValue.empty() ? std::optional<double>(0.55) : parseDouble(posValue);
    const auto count = countValue.empty() ? std::optional<int>(1) : parseInt(countValue);
    const auto hidIndex = parseInt(hidIndexValue);
    const auto hidTimeout = parseInt(hidTimeoutValue);
    if (directionValue.empty() || !parseDirectionValue(directionValue, &direction)) {
        err << "switch requires --direction 0|1|forward|reverse|left|right\n";
        return std::nullopt;
    }
    if (!pos || *pos < 0.0 || *pos > 1.0) {
        err << "invalid --pos; use 0.0..1.0\n";
        return std::nullopt;
    }
    if (!count || *count <= 0 || *count > 10) {
        err << "invalid --count; use 1..10\n";
        return std::nullopt;
    }
    if (!hidIndexValue.empty() && (!hidIndex || *hidIndex < 0)) {
        err << "invalid --hid-index; run hid-list first\n";
        return std::nullopt;
    }
    if (!hidTimeoutValue.empty() && (!hidTimeout || *hidTimeout <= 0)) {
        err << "invalid --hid-timeout-ms\n";
        return std::nullopt;
    }
    BuiltControlRequest built;
    built.request = "switch direction=" + std::to_string(direction) + " pos=" + fmtFloat(*pos, 6);
    if (!countValue.empty())
        built.request += " count=" + std::to_string(*count);
    if (hasArg(args, "--no-hid") || hasArg(args, "--flow-only"))
        built.request += " no-hid";
    if (!hidIndexValue.empty())
        built.request += " hid-index=" + std::to_string(*hidIndex);
    if (!hidTimeoutValue.empty())
        built.request += " hid-timeout-ms=" + std::to_string(*hidTimeout);
    if (hasArg(args, "--hid-dry-run"))
        built.request += " hid-dry-run";
    built.request += "\n";
    return built;
}

std::optional<BuiltControlRequest> buildClipboardControlRequest(const Args& args, std::size_t modeIndex,
                                                                std::ostream& err) {
    BuiltControlRequest built;
    if (hasArg(args, "--pull")) {
        built.request = "clipboard pull\n";
        return built;
    }
    std::string hex = argValue(args, "--hex");
    if (hex.empty())
        hex = argValue(args, "--data");
    const bool useStdin = hasArg(args, "--stdin");

    std::string positionalText;
    for (std::size_t i = modeIndex + 1; i < args.size(); ++i) {
        if (startsWith(args[i], "--"))
            continue;
        if (!positionalText.empty())
            positionalText += " ";
        positionalText += args[i];
    }

    const int inputModes = (!hex.empty() ? 1 : 0) + (!positionalText.empty() ? 1 : 0) + (useStdin ? 1 : 0);
    if (inputModes > 1) {
        err << "clipboard accepts only one input source: positional text, --hex/--data, or --stdin\n";
        return std::nullopt;
    }
    if (!positionalText.empty()) {
        hex = bytesToHex(positionalText);
    } else if (useStdin || (inputModes == 0 && stdinHasPipeData())) {
        auto encoded = stdinToHex();
        if (!encoded) {
            err << "clipboard stdin exceeds maximum control payload size\n";
            return std::nullopt;
        }
        hex = std::move(*encoded);
    }

    const std::string format = argValue(args, "--format");
    const std::string seq = argValue(args, "--seq");
    if (hasControlDelimiter(format) || hasControlDelimiter(seq)) {
        err << "invalid --format or --seq value\n";
        return std::nullopt;
    }
    if (hex.empty()) {
        err << "clipboard requires text, --hex <utf8-hex>, or piped stdin\n";
        return std::nullopt;
    }
    if (!isHexString(hex)) {
        err << "invalid --hex; use even-length hex\n";
        return std::nullopt;
    }
    built.request = "clipboard hex=" + hex;
    if (!format.empty())
        built.request += " format=" + format;
    if (!seq.empty())
        built.request += " seq=" + seq;
    built.request += "\n";
    return built;
}

int commandControl(const Args& inputArgs, std::ostream& out, std::ostream& err) {
    Args args = inputArgs;
    const auto routingOpt = extractPeerRouting(args, err);
    if (!routingOpt)
        return 2;
    const std::string& routing = *routingOpt;

    std::string host = argValue(args, "--host");
    if (host.empty())
        host = "127.0.0.1";
    const std::string portValue = argValue(args, "--port");
    int port = 59900;
    if (!portValue.empty()) {
        auto v = parseInt(portValue);
        if (!v) {
            err << "invalid --host/--port\n";
            return 2;
        }
        port = *v;
    }
    if (!validIpOrAny(host) || port <= 0 || port > 65535) {
        err << "invalid --host/--port\n";
        return 2;
    }
    std::string mode;
    std::size_t modeIndex = args.size();
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (!startsWith(args[i], "--") && args[i] != host && args[i] != portValue) {
            mode = args[i];
            modeIndex = i;
            break;
        }
    }
    if (mode.empty())
        mode = "status";

    const bool clipboardPull = (mode == "clipboard" || mode == "clip") && hasArg(args, "--pull");
    std::optional<BuiltControlRequest> built;
    if (mode == "status")
        built = BuiltControlRequest{.request = "status\n"};
    else if (mode == "advertise")
        built = buildAdvertiseControlRequest(args, err);
    else if (mode == "scan")
        built = buildScanControlRequest(args, err);
    else if (mode == "switch")
        built = buildSwitchControlRequest(args, err);
    else if (mode == "unpair")
        built = BuiltControlRequest{.request = "unpair\n"};
    else if (mode == "service-enable" || mode == "flow-enable")
        built = BuiltControlRequest{.request = "service-enable\n"};
    else if (mode == "service-disable" || mode == "flow-disable")
        built = BuiltControlRequest{.request = "service-disable\n"};
    else if (mode == "peer-enable")
        built = BuiltControlRequest{.request = "peer-enable\n"};
    else if (mode == "peer-disable")
        built = BuiltControlRequest{.request = "peer-disable\n"};
    else if (mode == "clipboard" || mode == "clip")
        built = buildClipboardControlRequest(args, modeIndex, err);
    else if (mode == "disable")
        built = BuiltControlRequest{.request = "disable\n"};
    else if (mode == "enable")
        built = BuiltControlRequest{.request = "enable\n"};
    else {
        err << "unknown control command: " << mode << "\n";
        return 2;
    }
    if (!built)
        return 2;

    if (!routing.empty()) {
        if (mode != "switch" && mode != "unpair" && mode != "peer-enable" && mode != "peer-disable" &&
            mode != "clipboard" && mode != "clip") {
            err << "peer routing options are not valid for " << mode << "\n";
            return 2;
        }
        built->request.insert(built->request.size() - 1, routing);
    }
    if (!routing.empty() || (mode == "advertise" && hasArg(args, "--add"))) {
        Bytes status;
        if (!queryControlStatus(host, port, &status)) {
            err << "could not verify multi-peer daemon capability\n";
            return 1;
        }
        auto fields = parseControlFields(status);
        if (fields["protocolVersion"] != "2" || fields["capabilities"] != "multi-peer") {
            err << "peer routing and additive pairing require a multi-peer-capable daemon\n";
            return 1;
        }
    }
    LocalControlClient client(host, port, {.readMs = built->responseTimeoutMs}, err);
    const auto result = client.exchange(built->request);
    if (!result.complete()) {
        client.reportFailure(result, err);
        return 1;
    }
    const auto& reply = result.response;
    if (clipboardPull) {
        std::string pinned = routing;
        const auto fields = parseControlFields(reply);
        if (fields.contains("peer-id") && fields.contains("connection"))
            pinned = " peer-id=" + fields.at("peer-id") + " connection=" + fields.at("connection");
        const auto exchange = [&](const Bytes& command, Bytes* response) {
            auto qualified = command;
            if (!pinned.empty() && !qualified.empty())
                qualified.insert(qualified.size() - 1, pinned);
            return controlRoundTrip(host, port, qualified, *response, err);
        };
        return commandClipboardPull(reply, exchange, out, err);
    }
    out << reply;
    out.flush();
    if (!startsWith(reply, "ok"))
        return 1;
    if (built->advertiseBlockMs > 0)
        return waitForAdvertiseCompletion(host, port, built->advertiseBlockMs, out,
                                          parseControlFields(reply)["peer-id"], hasArg(args, "--add"));
    return 0;
}

int commandClipboard(const Args& args, std::ostream& out, std::ostream& err) {
    Args controlArgs = args;
    controlArgs.insert(controlArgs.begin(), "clipboard");
    return commandControl(controlArgs, out, err);
}

int commandPair(const Args& args, std::ostream& out, std::ostream& err) {
    if (rejectRemovedLocalChannel(args, err))
        return 2;

    for (std::string_view option : {
             "--flow-channel",
             "--bind",
             "--host",
             "--broadcast",
             "--local-hostname",
             "--forever",
         }) {
        if (hasArg(args, std::string(option))) {
            err << "pair requires the daemon to already be running; configure " << option
                << " on logi-flow-cli daemon, then run pair to trigger daemon advertising\n";
            return 2;
        }
    }

    int timeoutMs = 60000;
    const auto timeoutValue = argValue(args, "--timeout-ms");
    if (!timeoutValue.empty()) {
        const auto parsedTimeout = parseInt(timeoutValue);
        if (!parsedTimeout || *parsedTimeout <= 0 || *parsedTimeout > 600000) {
            err << "invalid --timeout-ms; use 1..600000\n";
            return 2;
        }
        timeoutMs = *parsedTimeout;
    }

    const auto explicitPeer = argValue(args, "--peer");
    if (!explicitPeer.empty() && !validIpOrAny(explicitPeer)) {
        err << "invalid --peer address\n";
        return 2;
    }
    const bool noBlock = hasArg(args, "--no-block");

    Args controlArgs;
    const auto controlHost = argValue(args, "--control-host");
    if (!controlHost.empty()) {
        controlArgs.push_back("--host");
        controlArgs.push_back(controlHost);
    }

    const auto controlPort = argValue(args, "--control-port");
    if (!controlPort.empty()) {
        controlArgs.push_back("--port");
        controlArgs.push_back(controlPort);
    }

    controlArgs.push_back("advertise");
    controlArgs.push_back("--ms");
    controlArgs.push_back(std::to_string(timeoutMs));
    if (!explicitPeer.empty()) {
        controlArgs.push_back("--peer");
        controlArgs.push_back(explicitPeer);
    }
    controlArgs.push_back("--add");
    if (noBlock)
        controlArgs.push_back("--no-block");

    out << "pair requires running daemon; requesting advertise timeoutMs=" << timeoutMs << (noBlock ? " no-block" : "")
        << (!explicitPeer.empty() ? " peer=" + explicitPeer : std::string{}) << "\n";
    out.flush();

    const int result = commandControl(controlArgs, out, err);
    if (result != 0) {
        err << "pair did not complete; check the daemon response and peer status\n";
    }
    return result;
}

}  // namespace logi::flow::cli
