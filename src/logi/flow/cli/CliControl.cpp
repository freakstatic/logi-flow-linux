#include "logi/flow/cli/CliControl.hpp"

#include "logi/flow/cli/CliCommandOptions.hpp"
#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/CliControlProtocol.hpp"
#include "logi/flow/cli/CliOptionParser.hpp"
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
    constexpr std::size_t kMaxRawBytes{kMaxControlLineBytes / 2};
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

}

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
    const bool ttyWatch = options.watch && !options.raw && !options.json && isatty(STDOUT_FILENO) != 0;
    do {
        Bytes response;
        if (!queryControlStatus(options.host, options.port, &response) || !startsWith(response, "ok")) {
            if (!options.watch) {
                err << "could not reach daemon control at " << options.host << ":" << options.port
                    << ". Start it with `logi-flow-cli daemon` or run `logi-flow-cli setup`.\n";
                return 1;
            }
            if (ttyWatch)
                out << "\033[2J\033[H";
            else if (!first)
                out << "\n";
            out << "Daemon: unavailable at " << options.host << ":" << options.port << "\n";
        } else {
            if (ttyWatch)
                out << "\033[2J\033[H";
            else if (!first && options.watch)
                out << "\n---\n";
            if (options.raw)
                out << response;
            else if (options.json)
                out << formatJsonStatus(response);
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
    int advertiseBlockMs{0};
    int responseTimeoutMs{3000};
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
    if (hasArg(args, "stop") || hasArg(args, "--stop")) {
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

std::optional<BuiltControlRequest> buildPeerPlaceControlRequest(const Args& args, std::ostream& err) {
    const std::string side = lower(argValue(args, "--side"));
    if (side != "left" && side != "right") {
        err << "peer-place requires --side left|right\n";
        return std::nullopt;
    }
    return BuiltControlRequest{.request = "peer-place side=" + side + "\n"};
}

void stripOptionWithValue(Args& args, std::string_view option) {
    const std::string opt(option);
    const std::string prefix = opt + "=";
    for (std::size_t i = 0; i < args.size();) {
        if (args[i] == opt) {
            args.erase(args.begin() + static_cast<std::ptrdiff_t>(i),
                       args.begin() + static_cast<std::ptrdiff_t>(std::min(i + 2, args.size())));
        } else if (args[i].starts_with(prefix)) {
            args.erase(args.begin() + static_cast<std::ptrdiff_t>(i));
        } else {
            ++i;
        }
    }
}

std::vector<std::string> positionalArguments(const Args& args, const std::vector<std::string_view>& valueOptions) {
    std::vector<std::string> positional;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const auto& arg = args[i];
        if (arg.starts_with("--")) {
            if (arg.find('=') == std::string::npos &&
                std::ranges::any_of(valueOptions, [&](std::string_view opt) { return arg == opt; })) {
                ++i;
            }
            continue;
        }
        positional.push_back(arg);
    }
    return positional;
}

std::optional<std::string> resolveFriendlyPeerRouting(const std::string& host, int port, std::string_view selector,
                                                      bool needConnection, std::ostream& err) {
    Bytes status;
    if (!queryControlStatus(host, port, &status) || !startsWith(status, "ok")) {
        err << "could not reach daemon control at " << host << ":" << port
            << ". Start it with `logi-flow-cli daemon` or run `logi-flow-cli setup`.\n";
        return std::nullopt;
    }
    const auto peers = parseStatusPeers(status);
    std::string resolveError;
    const auto resolved = resolveStatusPeer(peers, selector, needConnection, &resolveError);
    if (!resolved) {
        err << resolveError << "\n";
        return std::nullopt;
    }
    std::string routing = " peer-id=" + resolved->id;
    if (needConnection || (!resolved->connection.empty() && resolved->connection != "0" && resolved->connected))
        routing += " connection=" + resolved->connection;
    return routing;
}

int commandControl(const Args& inputArgs, std::ostream& out, std::ostream& err) {
    if (hasArg(inputArgs, "--help") || hasArg(inputArgs, "-h")) {
        static_cast<void>(usageForTopic("control", out));
        return 0;
    }
    Args args = inputArgs;
    const auto routingOpt = extractPeerRouting(args, err);
    if (!routingOpt)
        return 2;
    std::string routing = *routingOpt;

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

    const bool peerRoutableMode = mode == "switch" || mode == "unpair" || mode == "peer-enable" ||
                                  mode == "peer-disable" || mode == "clipboard" || mode == "clip" ||
                                  mode == "peer-place";
    const bool needsConnection = mode == "switch" || mode == "clipboard" || mode == "clip" || mode == "peer-place";
    std::string peerSelector;
    if (peerRoutableMode && (hasArg(args, "--peer") || !argValue(args, "--peer").empty())) {
        peerSelector = argValue(args, "--peer");
        if (peerSelector.empty()) {
            err << "missing value for --peer\n";
            return 2;
        }
        stripOptionWithValue(args, "--peer");
        for (std::size_t i = 0; i < args.size(); ++i) {
            if (args[i] == mode) {
                modeIndex = i;
                break;
            }
        }
    }
    if (!peerSelector.empty()) {
        if (!routing.empty()) {
            err << "--peer cannot be combined with --peer-id/--connection\n";
            return 2;
        }
        const auto resolved = resolveFriendlyPeerRouting(host, port, peerSelector, needsConnection, err);
        if (!resolved)
            return 1;
        routing = *resolved;
    }

    auto validateControlOptions = [&](const std::vector<CliOptionDefinition>& extra, bool allowPositional) -> bool {
        Args checkArgs;
        checkArgs.reserve(args.size());
        for (std::size_t i = 0; i < args.size(); ++i) {
            if (i == modeIndex)
                continue;
            checkArgs.push_back(args[i]);
        }
        std::vector<CliOptionDefinition> defs{{"--host", true}, {"--port", true}};
        defs.insert(defs.end(), extra.begin(), extra.end());
        std::string optionError;
        const auto parsed = parseCliOptions(checkArgs, defs, allowPositional, "control " + mode, &optionError);
        if (!parsed) {
            err << optionError << "\n";
            return false;
        }
        if (mode == "advertise") {
            for (const auto& pos : parsed->positionals) {
                if (pos != "stop") {
                    err << "unexpected control advertise argument: " << pos << "\n";
                    return false;
                }
            }
        }
        return true;
    };

    const bool clipboardPull = (mode == "clipboard" || mode == "clip") && hasArg(args, "--pull");
    std::optional<BuiltControlRequest> built;
    if (mode == "status") {
        if (!validateControlOptions({}, false))
            return 2;
        built = BuiltControlRequest{.request = "status\n"};
    } else if (mode == "advertise") {
        if (!validateControlOptions({{"--stop", false},
                                     {"--seconds", true},
                                     {"--duration", true},
                                     {"--ms", true},
                                     {"--peer", true},
                                     {"--pair", false},
                                     {"--add", false},
                                     {"--no-block", false}},
                                    true))
            return 2;
        built = buildAdvertiseControlRequest(args, err);
    } else if (mode == "scan") {
        if (!validateControlOptions({{"--seconds", true},
                                     {"--duration", true},
                                     {"--timeout-ms", true},
                                     {"--passive", false},
                                     {"--debug", false}},
                                    false))
            return 2;
        built = buildScanControlRequest(args, err);
    } else if (mode == "switch") {
        if (!validateControlOptions({{"--direction", true},
                                     {"--pos", true},
                                     {"--count", true},
                                     {"--hid-index", true},
                                     {"--hid-timeout-ms", true},
                                     {"--no-hid", false},
                                     {"--flow-only", false},
                                     {"--hid-dry-run", false}},
                                    false))
            return 2;
        built = buildSwitchControlRequest(args, err);
    } else if (mode == "peer-place") {
        if (!validateControlOptions({{"--side", true}}, false))
            return 2;
        built = buildPeerPlaceControlRequest(args, err);
    } else if (mode == "unpair") {
        if (!validateControlOptions({}, false))
            return 2;
        built = BuiltControlRequest{.request = "unpair\n"};
    } else if (mode == "service-enable" || mode == "flow-enable") {
        if (!validateControlOptions({}, false))
            return 2;
        built = BuiltControlRequest{.request = "service-enable\n"};
    } else if (mode == "service-disable" || mode == "flow-disable") {
        if (!validateControlOptions({}, false))
            return 2;
        built = BuiltControlRequest{.request = "service-disable\n"};
    } else if (mode == "peer-enable") {
        if (!validateControlOptions({}, false))
            return 2;
        built = BuiltControlRequest{.request = "peer-enable\n"};
    } else if (mode == "peer-disable") {
        if (!validateControlOptions({}, false))
            return 2;
        built = BuiltControlRequest{.request = "peer-disable\n"};
    } else if (mode == "clipboard" || mode == "clip") {
        if (!validateControlOptions({{"--pull", false},
                                     {"--hex", true},
                                     {"--data", true},
                                     {"--stdin", false},
                                     {"--format", true},
                                     {"--seq", true}},
                                    true))
            return 2;
        built = buildClipboardControlRequest(args, modeIndex, err);
    } else if (mode == "disable") {
        if (!validateControlOptions({}, false))
            return 2;
        built = BuiltControlRequest{.request = "disable\n"};
    } else if (mode == "enable") {
        if (!validateControlOptions({}, false))
            return 2;
        built = BuiltControlRequest{.request = "enable\n"};
    } else {
        err << "unknown control command: " << mode << "\n";
        return 2;
    }
    if (!built)
        return 2;

    if (!routing.empty()) {
        if (!peerRoutableMode) {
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
    if (hasArg(args, "--help") || hasArg(args, "-h")) {
        static_cast<void>(usageForTopic("clipboard", out));
        return 0;
    }
    Args controlArgs = args;
    controlArgs.insert(controlArgs.begin(), "clipboard");
    return commandControl(controlArgs, out, err);
}

int commandPlace(const Args& args, std::ostream& out, std::ostream& err) {
    if (hasArg(args, "--help") || hasArg(args, "-h")) {
        static_cast<void>(usageForTopic("place", out));
        return 0;
    }
    std::string optionError;
    if (!parseCliOptions(
            args, {{"--host", true}, {"--port", true}, {"--peer", true}, {"--peer-id", true}, {"--connection", true}},
            true, "place", &optionError)) {
        err << optionError << "\n";
        return 2;
    }
    const auto positional = positionalArguments(args, {"--host", "--port", "--peer", "--peer-id", "--connection"});
    std::string peerSelector = argValue(args, "--peer");
    std::string side;
    if (positional.size() == 1) {
        side = lower(positional[0]);
    } else if (positional.size() == 2) {
        if (!peerSelector.empty()) {
            err << "usage: logi-flow-cli place [PEER] left|right\n";
            return 2;
        }
        peerSelector = positional[0];
        side = lower(positional[1]);
    } else {
        err << "usage: logi-flow-cli place [PEER] left|right\n";
        return 2;
    }
    if (side != "left" && side != "right") {
        err << "invalid side '" << side << "'; use left or right\n";
        return 2;
    }
    std::string host = argValue(args, "--host");
    if (host.empty())
        host = "127.0.0.1";
    const std::string portText = argValue(args, "--port");
    int port = 59900;
    if (!portText.empty()) {
        const auto parsedPort = parseInt(portText);
        if (!parsedPort || *parsedPort <= 0 || *parsedPort > 65535) {
            err << "invalid --host/--port\n";
            return 2;
        }
        port = *parsedPort;
    }
    Args controlArgs{"--host", host, "--port", std::to_string(port), "peer-place", "--side", side};
    if (const auto explicitId = argValue(args, "--peer-id"); !explicitId.empty()) {
        controlArgs.emplace_back("--peer-id");
        controlArgs.push_back(explicitId);
        if (const auto conn = argValue(args, "--connection"); !conn.empty()) {
            controlArgs.emplace_back("--connection");
            controlArgs.push_back(conn);
        }
    } else {
        const auto resolved = resolveFriendlyPeerRouting(host, port, peerSelector, true, err);
        if (!resolved)
            return 1;
        for (const auto& token : splitWhitespace(trim(*resolved))) {
            const auto eq = token.find('=');
            if (eq != std::string::npos) {
                controlArgs.push_back("--" + token.substr(0, eq));
                controlArgs.push_back(token.substr(eq + 1));
            }
        }
    }
    return commandControl(controlArgs, out, err);
}

int commandSwitch(const Args& args, std::ostream& out, std::ostream& err) {
    if (hasArg(args, "--help") || hasArg(args, "-h")) {
        static_cast<void>(usageForTopic("switch", out));
        return 0;
    }
    std::string optionError;
    if (!parseCliOptions(args,
                         {{"--host", true},
                          {"--port", true},
                          {"--peer", true},
                          {"--peer-id", true},
                          {"--connection", true},
                          {"--request-id", true},
                          {"--direction", true},
                          {"--pos", true},
                          {"--count", true},
                          {"--hid-index", true},
                          {"--hid-timeout-ms", true},
                          {"--no-hid", false},
                          {"--flow-only", false},
                          {"--hid-dry-run", false}},
                         true, "switch", &optionError)) {
        err << optionError << "\n";
        return 2;
    }
    const auto positional =
        positionalArguments(args, {"--host", "--port", "--peer", "--peer-id", "--connection", "--request-id",
                                   "--direction", "--pos", "--count", "--hid-index", "--hid-timeout-ms"});
    std::string peerSelector = argValue(args, "--peer");
    std::string direction = argValue(args, "--direction");
    for (const auto& item : positional) {
        std::uint32_t parsedDir = 0;
        if (direction.empty() && parseDirectionValue(item, &parsedDir)) {
            direction = item;
        } else if (peerSelector.empty()) {
            peerSelector = item;
        } else {
            err << "usage: logi-flow-cli switch [PEER] [left|right] [--pos 0..1]\n";
            return 2;
        }
    }
    std::string host = argValue(args, "--host");
    if (host.empty())
        host = "127.0.0.1";
    const std::string portText = argValue(args, "--port");
    int port = 59900;
    if (!portText.empty()) {
        const auto parsedPort = parseInt(portText);
        if (!parsedPort || *parsedPort <= 0 || *parsedPort > 65535) {
            err << "invalid --host/--port\n";
            return 2;
        }
        port = *parsedPort;
    }
    if (direction.empty()) {
        Bytes status;
        if (queryControlStatus(host, port, &status) && startsWith(status, "ok")) {
            std::string ignored;
            if (const auto target = resolveStatusPeer(parseStatusPeers(status), peerSelector, true, &ignored);
                target && !target->horizontalSide.empty()) {
                direction = target->horizontalSide;
            }
        }
    }
    if (direction.empty()) {
        err << "switch requires a direction (left or right), or a peer with a known horizontal side\n";
        return 2;
    }
    Args controlArgs;
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (!args[i].starts_with("--"))
            continue;
        if (args[i] == "--peer") {
            ++i;
            continue;
        }
        if (args[i].starts_with("--peer="))
            continue;
        controlArgs.push_back(args[i]);
        if (args[i].find('=') == std::string::npos && i + 1 < args.size() &&
            (args[i] == "--host" || args[i] == "--port" || args[i] == "--peer-id" || args[i] == "--connection" ||
             args[i] == "--request-id" || args[i] == "--direction" || args[i] == "--pos" || args[i] == "--count" ||
             args[i] == "--hid-index" || args[i] == "--hid-timeout-ms")) {
            controlArgs.push_back(args[++i]);
        }
    }
    if (argValue(controlArgs, "--direction").empty()) {
        controlArgs.emplace_back("--direction");
        controlArgs.push_back(direction);
    }
    if (argValue(controlArgs, "--peer-id").empty()) {
        const auto resolved = resolveFriendlyPeerRouting(host, port, peerSelector, true, err);
        if (!resolved)
            return 1;
        for (const auto& token : splitWhitespace(trim(*resolved))) {
            const auto eq = token.find('=');
            if (eq != std::string::npos) {
                controlArgs.push_back("--" + token.substr(0, eq));
                controlArgs.push_back(token.substr(eq + 1));
            }
        }
    }
    controlArgs.insert(controlArgs.begin(), "switch");
    return commandControl(controlArgs, out, err);
}

int commandToggleEnabled(const Args& args, bool enable, std::ostream& out, std::ostream& err) {
    if (hasArg(args, "--help") || hasArg(args, "-h")) {
        static_cast<void>(usageForTopic(enable ? "enable" : "disable", out));
        return 0;
    }
    std::string optionError;
    if (!parseCliOptions(
            args, {{"--host", true}, {"--port", true}, {"--peer", true}, {"--peer-id", true}, {"--connection", true}},
            true, enable ? "enable" : "disable", &optionError)) {
        err << optionError << "\n";
        return 2;
    }
    const auto positional = positionalArguments(args, {"--host", "--port", "--peer", "--peer-id", "--connection"});
    std::string peerSelector = argValue(args, "--peer");
    if (positional.size() == 1 && peerSelector.empty())
        peerSelector = positional[0];
    else if (positional.size() > 1 || (!positional.empty() && !peerSelector.empty())) {
        err << "usage: logi-flow-cli " << (enable ? "enable" : "disable") << " [PEER]\n";
        return 2;
    }
    std::string host = argValue(args, "--host");
    if (host.empty())
        host = "127.0.0.1";
    const std::string portText = argValue(args, "--port");
    int port = 59900;
    if (!portText.empty()) {
        const auto parsedPort = parseInt(portText);
        if (!parsedPort || *parsedPort <= 0 || *parsedPort > 65535) {
            err << "invalid --host/--port\n";
            return 2;
        }
        port = *parsedPort;
    }
    Args controlArgs{"--host", host, "--port", std::to_string(port)};
    const std::string explicitId = argValue(args, "--peer-id");
    if (peerSelector.empty() && explicitId.empty()) {
        controlArgs.emplace_back(enable ? "service-enable" : "service-disable");
        return commandControl(controlArgs, out, err);
    }
    controlArgs.emplace_back(enable ? "peer-enable" : "peer-disable");
    if (!explicitId.empty()) {
        controlArgs.emplace_back("--peer-id");
        controlArgs.push_back(explicitId);
        if (const auto conn = argValue(args, "--connection"); !conn.empty()) {
            controlArgs.emplace_back("--connection");
            controlArgs.push_back(conn);
        }
    } else {
        const auto resolved = resolveFriendlyPeerRouting(host, port, peerSelector, false, err);
        if (!resolved)
            return 1;
        for (const auto& token : splitWhitespace(trim(*resolved))) {
            const auto eq = token.find('=');
            if (eq != std::string::npos) {
                controlArgs.push_back("--" + token.substr(0, eq));
                controlArgs.push_back(token.substr(eq + 1));
            }
        }
    }
    return commandControl(controlArgs, out, err);
}

int commandUnpair(const Args& args, std::ostream& out, std::ostream& err) {
    if (hasArg(args, "--help") || hasArg(args, "-h")) {
        static_cast<void>(usageForTopic("unpair", out));
        return 0;
    }
    std::string optionError;
    if (!parseCliOptions(
            args, {{"--host", true}, {"--port", true}, {"--peer", true}, {"--peer-id", true}, {"--connection", true}},
            true, "unpair", &optionError)) {
        err << optionError << "\n";
        return 2;
    }
    const auto positional = positionalArguments(args, {"--host", "--port", "--peer", "--peer-id", "--connection"});
    std::string peerSelector = argValue(args, "--peer");
    if (positional.size() == 1 && peerSelector.empty())
        peerSelector = positional[0];
    else if (positional.size() > 1 || (!positional.empty() && !peerSelector.empty())) {
        err << "usage: logi-flow-cli unpair [PEER]\n";
        return 2;
    }
    std::string host = argValue(args, "--host");
    if (host.empty())
        host = "127.0.0.1";
    const std::string portText = argValue(args, "--port");
    int port = 59900;
    if (!portText.empty()) {
        const auto parsedPort = parseInt(portText);
        if (!parsedPort || *parsedPort <= 0 || *parsedPort > 65535) {
            err << "invalid --host/--port\n";
            return 2;
        }
        port = *parsedPort;
    }
    Args controlArgs{"--host", host, "--port", std::to_string(port), "unpair"};
    if (const auto explicitId = argValue(args, "--peer-id"); !explicitId.empty()) {
        controlArgs.emplace_back("--peer-id");
        controlArgs.push_back(explicitId);
        if (const auto conn = argValue(args, "--connection"); !conn.empty()) {
            controlArgs.emplace_back("--connection");
            controlArgs.push_back(conn);
        }
    } else {
        const auto resolved = resolveFriendlyPeerRouting(host, port, peerSelector, false, err);
        if (!resolved)
            return 1;
        for (const auto& token : splitWhitespace(trim(*resolved))) {
            const auto eq = token.find('=');
            if (eq != std::string::npos) {
                controlArgs.push_back("--" + token.substr(0, eq));
                controlArgs.push_back(token.substr(eq + 1));
            }
        }
    }
    return commandControl(controlArgs, out, err);
}

int commandPair(const Args& args, std::ostream& out, std::ostream& err) {
    if (hasArg(args, "--help") || hasArg(args, "-h")) {
        static_cast<void>(usageForTopic("pair", out));
        return 0;
    }
    if (rejectRemovedLocalChannel(args, err))
        return 2;

    for (std::string_view option : {
             "--flow-channel",
             "--bind",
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

    std::string optionError;
    if (!parseCliOptions(args,
                         {{"--peer", true},
                          {"--host", true},
                          {"--port", true},
                          {"--control-host", true},
                          {"--control-port", true},
                          {"--timeout-ms", true},
                          {"--no-block", false}},
                         false, "pair", &optionError)) {
        err << optionError << "\n";
        return 2;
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
    std::string controlHost = argValue(args, "--host");
    if (controlHost.empty())
        controlHost = argValue(args, "--control-host");
    if (!controlHost.empty()) {
        controlArgs.emplace_back("--host");
        controlArgs.push_back(controlHost);
    }

    std::string controlPort = argValue(args, "--port");
    if (controlPort.empty())
        controlPort = argValue(args, "--control-port");
    if (!controlPort.empty()) {
        controlArgs.emplace_back("--port");
        controlArgs.push_back(controlPort);
    }

    controlArgs.emplace_back("advertise");
    controlArgs.emplace_back("--ms");
    controlArgs.push_back(std::to_string(timeoutMs));
    if (!explicitPeer.empty()) {
        controlArgs.emplace_back("--peer");
        controlArgs.push_back(explicitPeer);
    }
    controlArgs.emplace_back("--add");
    if (noBlock)
        controlArgs.emplace_back("--no-block");

    out << "pair requires running daemon; requesting advertise timeoutMs=" << timeoutMs << (noBlock ? " no-block" : "")
        << (!explicitPeer.empty() ? " peer=" + explicitPeer : std::string{}) << "\n";
    out.flush();

    const int result = commandControl(controlArgs, out, err);
    if (result != 0) {
        err << "pair did not complete; check the daemon response and peer status\n";
    }
    return result;
}

}
