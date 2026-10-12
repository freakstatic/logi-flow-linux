
#include "logi/flow/cli/SessionControlHandler.hpp"

#include "logi/flow/cli/CliClipboard.hpp"
#include "logi/flow/cli/CliCommon.hpp"  // tokenValue, parseInt, parseDouble, fmtFloat, parseDirectionValue, startsWith, kControlClientRecvTimeoutMs
#include "logi/flow/cli/CliSettings.hpp"
#include "logi/flow/cli/SocketUtil.hpp"  // acceptPending, fdReadable, recv

#include <sys/socket.h>  // recv

#include <array>
#include <optional>

namespace logi::flow::cli {

namespace {
// Daemon-local timeout (ms) used only by SessionControlHandler.
constexpr std::int64_t kControlClientRecvTimeoutMs = 2000;
constexpr std::int64_t kFlowSocketReadMs = 1000;
constexpr std::size_t kMaxControlRequestBytes = 2 * 1024 * 1024;
}  // namespace

void SessionControlHandler::process() {
    if (!controlEnabled)
        return;
    while (true) {
        logi::flow::cli::UniqueFd client(logi::flow::cli::acceptPending(controlFd));
        if (!client)
            break;
        if (logi::flow::cli::fdReadable(client.get(), int(kControlClientRecvTimeoutMs))) {
            std::array<char, 4096> buf{};
            std::string request;
            bool requestTooLarge = false;
            while (request.size() < kMaxControlRequestBytes) {
                if (!request.empty() && request.back() == '\n')
                    break;
                if (request.empty() && !logi::flow::cli::fdReadable(client.get(), int(kControlClientRecvTimeoutMs)))
                    break;
                if (!request.empty() && !logi::flow::cli::fdReadable(client.get(), 100))
                    break;
                const ssize_t n = recv(client.get(), buf.data(), buf.size(), 0);
                if (n > 0) {
                    request.append(buf.data(), static_cast<std::size_t>(n));
                    if (request.size() > kMaxControlRequestBytes) {
                        requestTooLarge = true;
                        break;
                    }
                    if (request.find('\n') != std::string::npos)
                        break;
                    continue;
                }
                if (n < 0 && errno == EINTR)
                    continue;
                if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                    continue;
                break;
            }
            if (request.size() >= kMaxControlRequestBytes && request.find('\n') == std::string::npos)
                requestTooLarge = true;
            if (requestTooLarge) {
                (void)logi::flow::cli::writeAll(client.get(), Bytes("error control request too large\n"));
                continue;
            }
            const auto newline = request.find('\n');
            if (newline != std::string::npos)
                request.resize(newline);
            logi::flow::cli::Args tokens = logi::flow::cli::splitWhitespace(logi::flow::cli::trim(request));
            Bytes reply = dispatcher.handleServerControl(
                tokens, connected, peerHostName, peerChannelKnown, peerChannel, sessionFrames, sessionKeyId, [&]() {
                    std::string directionValue = logi::flow::cli::tokenValue(tokens, "direction");
                    std::string posValue = logi::flow::cli::tokenValue(tokens, "pos");
                    std::string countValue = logi::flow::cli::tokenValue(tokens, "count");
                    std::string hidIndexValue = logi::flow::cli::tokenValue(tokens, "hid-index");
                    std::string hidTimeoutValue = logi::flow::cli::tokenValue(tokens, "hid-timeout-ms");
                    std::uint32_t direction = 0;
                    const bool adaptiveRetry = countValue.empty();
                    auto posParsed =
                        posValue.empty() ? std::optional<double>(0.55) : logi::flow::cli::parseDouble(posValue);
                    auto countParsed =
                        countValue.empty() ? std::optional<int>(1) : logi::flow::cli::parseInt(countValue);
                    auto hidIndexParsed = logi::flow::cli::parseInt(hidIndexValue);
                    auto hidTimeoutParsed = hidTimeoutValue.empty() ? std::optional<int>(int(kFlowSocketReadMs))
                                                                    : logi::flow::cli::parseInt(hidTimeoutValue);
                    if (directionValue.empty() || !logi::flow::cli::parseDirectionValue(directionValue, &direction))
                        return Bytes("error invalid direction; use 0|1|forward|reverse|left|right\n");
                    if (!posParsed || *posParsed < 0.0 || *posParsed > 1.0)
                        return Bytes("error invalid pos; use 0.0..1.0\n");
                    if (!countParsed || *countParsed <= 0 || *countParsed > 10)
                        return Bytes("error invalid count; use 1..10\n");
                    if (!hidIndexValue.empty() && (!hidIndexParsed || *hidIndexParsed < 0))
                        return Bytes("error invalid hid-index; run hid-list first\n");
                    if (!hidTimeoutParsed || *hidTimeoutParsed <= 0)
                        return Bytes("error invalid hid-timeout-ms\n");
                    std::string message;
                    bool sent =
                        sendInitiateFlowCommand(direction, float(*posParsed), *countParsed, adaptiveRetry, &message);
                    out << "control " << message
                        << "; queued optimistic local HID switch; awaiting peer SetCurrentHost confirmation\n";
                    if (!sent)
                        return Bytes("error " + message + "\n");
                    return Bytes("ok switch requested direction=" + std::to_string(direction) +
                                 " pos=" + logi::flow::cli::fmtFloat(*posParsed) +
                                 " count=" + std::to_string(*countParsed) + "\n");
                });
            // Handle deferred commands requiring session context
            {
                std::string replyStr(reply.begin(), reply.end());
                if (logi::flow::cli::startsWith(replyStr, "defer:unpair")) {
                    connected = false;
                    reply = Bytes("ok unpaired\n");
                } else if (logi::flow::cli::startsWith(replyStr, "defer:disable") ||
                           logi::flow::cli::startsWith(replyStr, "defer:enable") ||
                           logi::flow::cli::startsWith(replyStr, "defer:peer-disable") ||
                           logi::flow::cli::startsWith(replyStr, "defer:peer-enable")) {
                    const bool enable = logi::flow::cli::startsWith(replyStr, "defer:enable") ||
                                        logi::flow::cli::startsWith(replyStr, "defer:peer-enable");
                    if (!connected || !peerChannelKnown)
                        reply = Bytes("error no active Flow session with known peer\n");
                    else {
                        const auto responseCounter = std::uint32_t(lastSettingsCounter + 1);
                        std::string msg;
                        reply = logi::flow::cli::sendPeerSettingsControlFrame(
                            sock, sessionKeyId, sessionKey, localHostName, std::uint32_t(localChannel),
                            localKeyboardChannel, peerHostName, peerChannel, peerChannel, responseCounter, enable, true,
                            bootstrapKeyId, bootstrapKey, keyboardLinkTail, &msg);
                        if (logi::flow::cli::startsWith(reply, "ok")) {
                            peerState.enabled = enable;
                            saveKnownPeerState(peerState);
                            lastSettingsCounter = responseCounter;
                            out << "control " << (enable ? "enable" : "disable") << ": " << msg << "\n";
                        }
                    }
                } else if (logi::flow::cli::startsWith(replyStr, "defer:refresh-devices")) {
                    if (!connected || !peerChannelKnown)
                        reply = Bytes("error no active Flow session with known peer\n");
                    else {
                        const auto responseCounter = std::uint32_t(lastSettingsCounter + 1);
                        std::string msg;
                        reply = logi::flow::cli::sendPeerSettingsControlFrame(
                            sock, sessionKeyId, sessionKey, localHostName, std::uint32_t(localChannel),
                            localKeyboardChannel, peerHostName, peerChannel, peerChannel, responseCounter,
                            peerState.enabled, true, bootstrapKeyId, bootstrapKey, keyboardLinkTail, &msg);
                        if (logi::flow::cli::startsWith(reply, "ok")) {
                            lastSettingsCounter = responseCounter;
                            out << "control refresh-devices: " << msg << "\n";
                            reply = Bytes("ok devices reloaded and SettingsPacket sent\n");
                        }
                    }
                } else if (logi::flow::cli::startsWith(replyStr, "defer:clipboard-file")) {
                    std::string msg;
                    reply = logi::flow::cli::sendClipboardFileControlFrames(
                        sock, sessionKeyId, sessionKey, localHostName, clipboardState, tokens, &msg);
                    if (logi::flow::cli::startsWith(reply, "ok"))
                        out << "control " << msg << "\n";
                } else if (logi::flow::cli::startsWith(replyStr, "defer:clipboard")) {
                    std::string msg;
                    // sendClipboardControlFrames no longer needs localChannel /
                    // bootstrapKeyId / bootstrapKey — the simplified clipboard
                    // protocol derives those from the current session.
                    reply = logi::flow::cli::sendClipboardControlFrames(sock, sessionKeyId, sessionKey, localHostName,
                                                                        clipboardState, tokens, &msg);
                    if (logi::flow::cli::startsWith(reply, "ok"))
                        out << "control " << msg << "\n";
                }
            }
            (void)logi::flow::cli::writeAll(client.get(), reply);
        }
    }
}

}  // namespace logi::flow::cli
