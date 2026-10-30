
#include "logi/flow/cli/CliControl.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/CliCommandOptions.hpp"
#include "logi/flow/cli/CliControlProtocol.hpp"
#include "logi/flow/cli/CliUsage.hpp"
#include "logi/flow/cli/SocketUtil.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <iostream>
#include <sstream>
#include <system_error>
#include <unistd.h>
#include <vector>

namespace logi::flow::cli {

namespace {

constexpr std::size_t kMaxControlLineBytes = std::size_t{2} * 1024 * 1024;

std::string stdinToHex() {
    std::ostringstream buffer;
    buffer << std::cin.rdbuf();
    return bytesToHex(buffer.str());
}

bool stdinHasPipeData() {
    return !isatty(STDIN_FILENO);
}

bool readControlLine(int fd, int timeoutMs, Bytes* response) {
    if (fd < 0 || response == nullptr)
        return false;
    response->clear();
    const auto started = Clock::now();
    std::array<char, 8192> buffer{};
    while (response->size() < kMaxControlLineBytes) {
        const int remaining = timeoutMs - static_cast<int>(elapsedMs(started));
        if (remaining <= 0 || !fdReadable(fd, remaining))
            return false;
        const ssize_t count = recv(fd, buffer.data(), buffer.size(), 0);
        if (count > 0) {
            if (static_cast<std::size_t>(count) > kMaxControlLineBytes - response->size())
                return false;
            response->append(buffer.data(), static_cast<std::size_t>(count));
            const auto newline = response->find('\n');
            if (newline != Bytes::npos) {
                response->resize(newline + 1);
                return true;
            }
            continue;
        }
        if (count == 0)
            return !response->empty();
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
            continue;
        return false;
    }
    return false;
}

bool controlRoundTrip(const std::string& host, int port, const std::string& request, Bytes* response,
                      std::ostream& err) {
    UniqueFd fd(connectTcp(host, static_cast<std::uint16_t>(port), 2000, err));
    if (!fd) {
        const std::error_code error(errno, std::generic_category());
        err << "failed to connect to control " << host << ":" << port << ": " << error.message() << "\n";
        return false;
    }
    if (!writeAll(fd.get(), request)) {
        err << "failed to write control request\n";
        return false;
    }
    if (!readControlLine(fd.get(), 10000, response)) {
        err << "control command timed out or returned an oversized response\n";
        return false;
    }
    return true;
}

int commandClipboardPull(const std::string& host, int port, const Bytes& initialReply, std::ostream& out,
                         std::ostream& err) {
    const auto metadata = parseControlFields(initialReply);
    if (!startsWith(initialReply, "ok")) {
        out << initialReply;
        return 1;
    }
    if (!metadata.contains("pending") || metadata.at("pending") != "1") {
        out << initialReply;
        return 0;
    }

    const std::string clipboardId = metadata.contains("clipboardId") ? metadata.at("clipboardId") : std::string{};
    const std::string type = metadata.contains("type") ? metadata.at("type") : std::string{};
    if (clipboardId.empty()) {
        err << "clipboard pull response omitted clipboardId\n";
        return 1;
    }

    auto requestChunk = [&](const std::string& request, const std::string& expectedType, std::uint64_t offset,
                            std::uint64_t totalSize, Bytes* chunk) {
        Bytes response;
        if (!controlRoundTrip(host, port, request, &response, err))
            return false;
        std::string parseError;
        if (!parseClipboardChunk(response, expectedType, clipboardId, offset, totalSize, chunk, &parseError)) {
            err << parseError << "\n";
            return false;
        }
        return true;
    };

    std::ostringstream result;
    if (type == "text") {
        std::uint64_t totalSize = 0;
        if (!parseControlSize(metadata, "totalSize", kMaxClipboardTransferBytes, &totalSize)) {
            err << "invalid clipboard text size\n";
            return 1;
        }
        Bytes data;
        data.reserve(static_cast<std::size_t>(totalSize));
        for (std::uint64_t offset = 0; offset < totalSize;) {
            const auto length = std::min<std::uint64_t>(kClipboardChunkBytes, totalSize - offset);
            Bytes chunk;
            const std::string request = "clipboard pull text-offset=" + std::to_string(offset) +
                                        " length=" + std::to_string(length) + "\n";
            if (!requestChunk(request, "text-chunk", offset, totalSize, &chunk))
                return 1;
            data += chunk;
            offset += chunk.size();
        }
        result << "ok clipboard pending=1 type=text clipboardId=" << clipboardId << " format="
               << (metadata.contains("format") ? metadata.at("format") : std::string{}) << " hex=" << bytesToHex(data)
               << "\n";
    } else if (type == "file") {
        if (!metadata.contains("ready") || metadata.at("ready") != "1") {
            out << initialReply;
            return 0;
        }
        std::uint64_t count = 0;
        if (!parseControlSize(metadata, "clipboardFileCount", 128, &count)) {
            err << "invalid clipboard file count\n";
            return 1;
        }
        struct PulledFile {
            std::string nameHex;
            std::string dataHex;
            std::uint64_t size = 0;
        };
        std::vector<PulledFile> files;
        files.reserve(static_cast<std::size_t>(count));
        std::uint64_t totalBytes = 0;
        for (std::size_t i = 0; i < static_cast<std::size_t>(count); ++i) {
            const std::string prefix = "clipboardFile" + std::to_string(i);
            if (!metadata.contains(prefix + "NameHex")) {
                err << "clipboard file metadata omitted a filename\n";
                return 1;
            }
            PulledFile file;
            file.nameHex = metadata.at(prefix + "NameHex");
            Bytes decodedName;
            if (!decodeControlHex(file.nameHex, &decodedName)) {
                err << "invalid clipboard filename encoding\n";
                return 1;
            }
            if (!parseControlSize(metadata, prefix + "Size", kMaxClipboardTransferBytes, &file.size) ||
                file.size > kMaxClipboardTransferBytes - totalBytes) {
                err << "clipboard file set exceeds size limit\n";
                return 1;
            }
            totalBytes += file.size;
            Bytes data;
            data.reserve(static_cast<std::size_t>(file.size));
            for (std::uint64_t offset = 0; offset < file.size;) {
                const auto length = std::min<std::uint64_t>(kClipboardChunkBytes, file.size - offset);
                Bytes chunk;
                const std::string request = "clipboard pull file-index=" + std::to_string(i) +
                                            " offset=" + std::to_string(offset) +
                                            " length=" + std::to_string(length) + "\n";
                if (!requestChunk(request, "file-chunk", offset, file.size, &chunk))
                    return 1;
                data += chunk;
                offset += chunk.size();
            }
            file.dataHex = bytesToHex(data);
            files.push_back(std::move(file));
        }
        result << "ok clipboard pending=1 type=file clipboardId=" << clipboardId << " clipboardFileCount="
               << files.size();
        for (std::size_t i = 0; i < files.size(); ++i)
            result << " clipboardFile" << i << "NameHex=" << files[i].nameHex << " clipboardFile" << i
                   << "Hex=" << files[i].dataHex;
        result << "\n";
    } else {
        err << "unsupported clipboard pull response type: " << type << "\n";
        return 1;
    }

    const std::string output = result.str();
    out << output;
    out.flush();
    if (!out) {
        err << "could not write clipboard data to stdout; update remains pending\n";
        return 1;
    }

    Bytes ack;
    if (!controlRoundTrip(host, port, makeClipboardAckRequest(clipboardId), &ack, err) ||
        !isClipboardAckSuccess(ack)) {
        err << "clipboard data was retrieved but could not be acknowledged\n";
        return 1;
    }
    return 0;
}

}  // namespace

bool queryControlStatus(const std::string& host, int port, Bytes* reply) {
    std::ostringstream ignored;
    UniqueFd fd(connectTcp(host, static_cast<std::uint16_t>(port), 500, ignored));
    if (!fd)
        return false;
    if (!writeAll(fd.get(), "status\n"))
        return false;
    Bytes response;
    if (!readControlLine(fd.get(), 1000, &response))
        return false;
    if (reply)
        *reply = std::move(response);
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
    const bool clipboardPull = (mode == "clipboard" || mode == "clip") && hasArg(args, "--pull");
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
                ok = v.has_value();
                if (v)
                    advertiseBlockMs = *v;
                request = "advertise ms=" + msValue;
            } else if (!secondsValue.empty()) {
                auto v = parseDouble(secondsValue);
                ok = v && *v > 0.0 && *v <= 600.0;
                if (ok)
                    advertiseBlockMs = static_cast<int>(*v * 1000.0);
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
            ok = v.has_value();
            if (v)
                scanMs = *v;
            request += " timeout-ms=" + timeoutValue;
        } else if (!secondsValue.empty()) {
            auto v = parseDouble(secondsValue);
            ok = v && *v > 0.0 && *v <= 30.0;
            if (ok)
                scanMs = static_cast<int>(*v * 1000.0);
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
    UniqueFd fd(connectTcp(host, static_cast<std::uint16_t>(port), 2000, err));
    if (!fd) {
        const std::error_code error(errno, std::generic_category());
        err << "failed to connect to control " << host << ":" << port << ": " << error.message() << "\n";
        return 1;
    }
    if (!writeAll(fd.get(), request)) {
        err << "failed to write control request\n";
        return 1;
    }
    Bytes reply;
    if (!readControlLine(fd.get(), responseTimeoutMs, &reply)) {
        err << "control command timed out or returned an oversized response\n";
        return 1;
    }
    if (clipboardPull)
        return commandClipboardPull(host, port, reply, out, err);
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
