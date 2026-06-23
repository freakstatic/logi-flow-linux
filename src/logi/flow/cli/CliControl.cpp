
#include "logi/flow/cli/CliControl.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/CliUsage.hpp"
#include "logi/flow/cli/SocketUtil.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <iostream>
#include <sstream>
#include <unistd.h>

namespace logi::flow::cli {

namespace {

std::string stdinToHex() {
    std::ostringstream buffer;
    buffer << std::cin.rdbuf();
    return bytesToHex(buffer.str());
}

bool stdinHasPipeData() {
    return !isatty(STDIN_FILENO);
}

}  // namespace

bool queryControlStatus(const std::string& host, int port, Bytes* reply) {
    std::ostringstream ignored;
    UniqueFd fd(connectTcp(host, static_cast<std::uint16_t>(port), 500, ignored));
    if (!fd)
        return false;
    if (!writeAll(fd.get(), "status\n"))
        return false;
    std::array<char, 4096> buf{};
    if (!fdReadable(fd.get(), 500))
        return false;
    const ssize_t n = recv(fd.get(), buf.data(), buf.size(), 0);
    if (n <= 0)
        return false;
    if (reply)
        reply->assign(buf.data(), static_cast<std::size_t>(n));
    return true;
}

int waitForAdvertiseCompletion(const std::string& host, int port, int timeoutMs, std::ostream& out) {
    const auto start = Clock::now();
    while (elapsedMs(start) < timeoutMs) {
        Bytes status;
        if (queryControlStatus(host, port, &status) && status.find("connected=1") != Bytes::npos) {
            out << "advertise completed: peer connected\n";
            return 0;
        }
        const int remaining = timeoutMs - static_cast<int>(elapsedMs(start));
        sleepMs(std::min(250, std::max(1, remaining)));
    }
    return 0;
}

int commandControl(const Args& args, std::ostream& out, std::ostream& err) {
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
    for (const auto& arg : args)
        if (!startsWith(arg, "--") && arg != host && arg != portValue) {
            mode = arg;
            break;
        }
    for (std::size_t i = 0; i < args.size(); ++i)
        if (!startsWith(args[i], "--") && args[i] != host && args[i] != portValue) {
            modeIndex = i;
            break;
        }
    if (mode.empty())
        mode = "status";
    std::string request;
    int advertiseBlockMs = 0;
    int responseTimeoutMs = 3000;
    if (mode == "status")
        request = "status\n";
    else if (mode == "advertise") {
        if (hasArg(args, "stop"))
            request = "advertise stop\n";
        else {
            std::string secondsValue = argValue(args, "--seconds");
            if (secondsValue.empty())
                secondsValue = argValue(args, "--duration");
            std::string msValue = argValue(args, "--ms");
            std::string peerValue = argValue(args, "--peer");
            bool ok = true;
            if (!msValue.empty()) {
                auto v = parseInt(msValue);
                ok = bool(v);
                if (v)
                    advertiseBlockMs = *v;
                request = "advertise ms=" + msValue;
            } else if (!secondsValue.empty()) {
                auto v = parseDouble(secondsValue);
                ok = bool(v);
                if (v)
                    advertiseBlockMs = int(*v * 1000.0);
                request = "advertise seconds=" + secondsValue;
            } else {
                advertiseBlockMs = 30000;
                request = "advertise seconds=30";
            }
            if (!peerValue.empty()) {
                if (!validIpOrAny(peerValue)) {
                    err << "invalid --peer address\n";
                    return 2;
                }
                request += " peer=" + peerValue;
            }
            if (hasArg(args, "--pair"))
                request += " pair";
            request += "\n";
            if (!ok || advertiseBlockMs <= 0 || advertiseBlockMs > 600000) {
                err << "invalid advertise duration; use --seconds/--ms up to 600s\n";
                return 2;
            }
            if (hasArg(args, "--no-block"))
                advertiseBlockMs = 0;
        }
    } else if (mode == "scan") {
        std::string secondsValue = argValue(args, "--seconds");
        if (secondsValue.empty())
            secondsValue = argValue(args, "--duration");
        std::string timeoutValue = argValue(args, "--timeout-ms");
        int scanMs = 3000;
        bool ok = true;
        request = "scan";
        if (!timeoutValue.empty()) {
            auto v = parseInt(timeoutValue);
            ok = bool(v);
            if (v)
                scanMs = *v;
            request += " timeout-ms=" + timeoutValue;
        } else if (!secondsValue.empty()) {
            auto v = parseDouble(secondsValue);
            ok = bool(v);
            if (v)
                scanMs = int(*v * 1000.0);
            request += " seconds=" + secondsValue;
        }
        if (!ok || scanMs <= 0 || scanMs > 30000) {
            err << "invalid scan duration; use --seconds/--timeout-ms up to 30s\n";
            return 2;
        }
        responseTimeoutMs = scanMs + 1500;
        if (hasArg(args, "--passive"))
            request += " passive";
        if (hasArg(args, "--debug"))
            request += " debug";
        request += "\n";
    } else if (mode == "switch") {
        std::string directionValue = argValue(args, "--direction");
        std::string posValue = argValue(args, "--pos");
        std::string countValue = argValue(args, "--count");
        std::string hidIndexValue = argValue(args, "--hid-index");
        std::string hidTimeoutValue = argValue(args, "--hid-timeout-ms");
        std::uint32_t direction = 0;
        auto pos = posValue.empty() ? std::optional<double>(0.55) : parseDouble(posValue);
        auto count = countValue.empty() ? std::optional<int>(1) : parseInt(countValue);
        auto hidIndex = parseInt(hidIndexValue);
        auto hidTimeout = parseInt(hidTimeoutValue);
        if (directionValue.empty() || !parseDirectionValue(directionValue, &direction)) {
            err << "switch requires --direction 0|1|forward|reverse|left|right\n";
            return 2;
        }
        if (!pos || *pos < 0.0 || *pos > 1.0) {
            err << "invalid --pos; use 0.0..1.0\n";
            return 2;
        }
        if (!count || *count <= 0 || *count > 10) {
            err << "invalid --count; use 1..10\n";
            return 2;
        }
        if (!hidIndexValue.empty() && (!hidIndex || *hidIndex < 0)) {
            err << "invalid --hid-index; run hid-list first\n";
            return 2;
        }
        if (!hidTimeoutValue.empty() && (!hidTimeout || *hidTimeout <= 0)) {
            err << "invalid --hid-timeout-ms\n";
            return 2;
        }
        request = "switch direction=" + std::to_string(direction) + " pos=" + fmtFloat(*pos, 6);
        if (!countValue.empty())
            request += " count=" + std::to_string(*count);
        if (hasArg(args, "--no-hid") || hasArg(args, "--flow-only"))
            request += " no-hid";
        if (!hidIndexValue.empty())
            request += " hid-index=" + std::to_string(*hidIndex);
        if (!hidTimeoutValue.empty())
            request += " hid-timeout-ms=" + std::to_string(*hidTimeout);
        if (hasArg(args, "--hid-dry-run"))
            request += " hid-dry-run";
        request += "\n";
    } else if (mode == "unpair") {
        request = "unpair\n";
    } else if (mode == "service-enable" || mode == "flow-enable") {
        request = "service-enable\n";
    } else if (mode == "service-disable" || mode == "flow-disable") {
        request = "service-disable\n";
    } else if (mode == "peer-enable") {
        request = "peer-enable\n";
    } else if (mode == "peer-disable") {
        request = "peer-disable\n";
    } else if (mode == "clipboard" || mode == "clip") {
        if (hasArg(args, "--pull")) {
            request = "clipboard pull\n";
        } else {
            std::string hex = argValue(args, "--hex");
            if (hex.empty())
                hex = argValue(args, "--data");
            const bool useStdin = hasArg(args, "--stdin");

            std::string positionalText;
            if (modeIndex < args.size()) {
                for (std::size_t i = modeIndex + 1; i < args.size(); ++i) {
                    if (startsWith(args[i], "--"))
                        continue;
                    if (!positionalText.empty())
                        positionalText += " ";
                    positionalText += args[i];
                }
            }

            int inputModes = 0;
            inputModes += !hex.empty() ? 1 : 0;
            inputModes += !positionalText.empty() ? 1 : 0;
            inputModes += useStdin ? 1 : 0;
            if (inputModes > 1) {
                err << "clipboard accepts only one input source: positional text, --hex/--data, or --stdin\n";
                return 2;
            }

            if (!positionalText.empty()) {
                hex = bytesToHex(positionalText);
            } else if (useStdin || (inputModes == 0 && stdinHasPipeData())) {
                hex = stdinToHex();
            }

            std::string format = argValue(args, "--format");
            std::string seq = argValue(args, "--seq");
            if (hex.empty()) {
                err << "clipboard requires text, --hex <utf8-hex>, or piped stdin\n";
                return 2;
            }
            if (!isHexString(hex)) {
                err << "invalid --hex; use even-length hex\n";
                return 2;
            }
            request = "clipboard hex=" + hex;
            if (!format.empty())
                request += " format=" + format;
            if (!seq.empty())
                request += " seq=" + seq;
            request += "\n";
        }
    } else if (mode == "disable") {
        request = "disable\n";
    } else if (mode == "enable") {
        request = "enable\n";
    } else {
        err << "unknown control command: " << mode << "\n";
        return 2;
    }
    UniqueFd fd(connectTcp(host, std::uint16_t(port), 2000, err));
    if (!fd) {
        err << "failed to connect to control " << host << ":" << port << ": " << strerror(errno) << "\n";
        return 1;
    }
    if (!writeAll(fd.get(), request)) {
        err << "failed to write control request\n";
        return 1;
    }
    Bytes reply;
    std::array<char, 4096> buf{};
    if (!fdReadable(fd.get(), responseTimeoutMs)) {
        err << "control command timed out\n";
        return 1;
    }
    ssize_t n = recv(fd.get(), buf.data(), buf.size(), 0);
    if (n > 0)
        reply.assign(buf.data(), std::size_t(n));
    out << reply;
    out.flush();
    if (!startsWith(reply, "ok"))
        return 1;
    if (advertiseBlockMs > 0)
        return waitForAdvertiseCompletion(host, port, advertiseBlockMs, out);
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
    controlArgs.push_back("--pair");
    if (noBlock)
        controlArgs.push_back("--no-block");

    out << "pair requires running daemon; requesting advertise timeoutMs=" << timeoutMs << (noBlock ? " no-block" : "")
        << (!explicitPeer.empty() ? " peer=" + explicitPeer : std::string{}) << "\n";
    out.flush();

    const int result = commandControl(controlArgs, out, err);
    if (result != 0) {
        err << "pair failed: daemon control socket is not available; start logi-flow-cli daemon first\n";
    }
    return result;
}

}  // namespace logi::flow::cli
