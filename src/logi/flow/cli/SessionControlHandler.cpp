
#include "logi/flow/cli/SessionControlHandler.hpp"

#include "logi/flow/cli/CliClipboard.hpp"
#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/CliSettings.hpp"
#include "logi/flow/cli/SocketUtil.hpp"
#include "logi/flow/cli/SessionControlBridge.hpp"

#include <sys/socket.h>

#include <optional>

namespace logi::flow::cli {

namespace {
constexpr std::int64_t kFlowSocketReadMs = 1000;
}  // namespace

void SessionControlHandler::process() {
    if (!controlEnabled)
        return;
    controlInput.process(controlFd, [&](const std::string& request) {
            if (protocol)
                importControlState(*protocol, peerState, localKeyboardChannel, keyboardLinkTail, lastSettingsCounter);
            logi::flow::cli::Args tokens = logi::flow::cli::splitWhitespace(logi::flow::cli::trim(request));
            Bytes reply = dispatcher.handleServerControl(
                tokens, connected, readiness.ready(), peerHostName, peerChannelKnown, peerChannel, sessionFrames,
                sessionKeyId, [&]() {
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
                    auto hidTimeoutParsed = hidTimeoutValue.empty()
                                                ? std::optional<int>(static_cast<int>(kFlowSocketReadMs))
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
                    const auto policy = parseHidSwitchPolicy(tokens, &message);
                    if (!policy)
                        return Bytes("error " + message + "\n");
                    bool sent = sendInitiateFlowCommand(direction, static_cast<float>(*posParsed), *countParsed,
                                                        adaptiveRetry, *policy, &message);
                    out << "control " << message
                        << "; local HID policy applied; awaiting peer SetCurrentHost confirmation\n";
                    if (!sent)
                        return Bytes("error " + message + "\n");
                    return Bytes("ok switch requested direction=" + std::to_string(direction) +
                                 " pos=" + logi::flow::cli::fmtFloat(*posParsed) +
                                 " count=" + std::to_string(*countParsed) + "\n");
                },
                [&](std::string* message) {
                    if (!connected || !peerChannelKnown || sock < 0)
                        return false;
                    if (protocol) {
                        const auto result = protocol->removePeer();
                        if (message)
                            *message = "sent Flow removal SettingsPacket";
                        return result && result.value();
                    }
                    const std::uint32_t counter = lastSettingsCounter + 1;
                    const bool sent = logi::flow::cli::sendPeerRemoveFromFlowControlFrame(
                        sock, sessionKeyId, sessionKey, static_cast<std::uint32_t>(localChannel), peerChannel, counter,
                        bootstrapKeyId, bootstrapKey, keyboardLinkTail, message);
                    if (sent)
                        lastSettingsCounter = counter;
                    return sent;
                });
            {
                std::string replyStr(reply.begin(), reply.end());
                if (logi::flow::cli::startsWith(replyStr, "defer:unpair")) {
                    unpairRequested = true;
                    readiness.remove();
                    if (sock >= 0)
                        shutdown(sock, SHUT_WR);
                    connected = false;
                    reply = Bytes("ok local peer state cleared; remote removal unconfirmed\n");
                } else if (logi::flow::cli::startsWith(replyStr, "defer:disable") ||
                           logi::flow::cli::startsWith(replyStr, "defer:enable") ||
                           logi::flow::cli::startsWith(replyStr, "defer:peer-disable") ||
                           logi::flow::cli::startsWith(replyStr, "defer:peer-enable")) {
                    const bool enable = logi::flow::cli::startsWith(replyStr, "defer:enable") ||
                                        logi::flow::cli::startsWith(replyStr, "defer:peer-enable");
                    if (!connected || !peerChannelKnown)
                        reply = Bytes("error no active Flow session with known peer\n");
                    else if (protocol) {
                        reply = applySessionSettings(*protocol, peerState, lastSettingsCounter, enable);
                    } else {
                        const auto responseCounter = static_cast<std::uint32_t>(lastSettingsCounter + 1);
                        std::string msg;
                        reply = logi::flow::cli::sendPeerSettingsControlFrame(
                            sock, sessionKeyId, sessionKey, localHostName, static_cast<std::uint32_t>(localChannel),
                            localKeyboardChannel, peerHostName, peerChannel, peerKeyboardChannel, responseCounter,
                            enable, true, bootstrapKeyId, bootstrapKey, keyboardLinkTail, &msg);
                        if (logi::flow::cli::startsWith(reply, "ok")) {
                            peerState.enabled = enable;
                            const bool persisted = saveKnownPeerState(peerState);
                            lastSettingsCounter = responseCounter;
                            out << "control " << (enable ? "enable" : "disable") << ": " << msg << "\n";
                            if (!persisted)
                                reply = Bytes("error peer Settings sent but failed to persist peer state; runtime setting applied\n");
                        }
                    }
                } else if (logi::flow::cli::startsWith(replyStr, "defer:refresh-devices")) {
                    if (protocol)
                        importControlState(*protocol, peerState, localKeyboardChannel, keyboardLinkTail, lastSettingsCounter);
                    if (!connected || !peerChannelKnown)
                        reply = Bytes("error no active Flow session with known peer\n");
                    else if (protocol) {
                        reply = applySessionSettings(*protocol, peerState, lastSettingsCounter, std::nullopt);
                    } else {
                        const auto responseCounter = static_cast<std::uint32_t>(lastSettingsCounter + 1);
                        std::string msg;
                        reply = logi::flow::cli::sendPeerSettingsControlFrame(
                            sock, sessionKeyId, sessionKey, localHostName, static_cast<std::uint32_t>(localChannel),
                            localKeyboardChannel, peerHostName, peerChannel, peerKeyboardChannel, responseCounter,
                            peerState.enabled, true, bootstrapKeyId, bootstrapKey, keyboardLinkTail, &msg);
                        if (logi::flow::cli::startsWith(reply, "ok")) {
                            lastSettingsCounter = responseCounter;
                            out << "control refresh-devices: " << msg << "\n";
                            reply = Bytes("ok devices reloaded and SettingsPacket sent\n");
                        }
                    }
                } else if (replyStr == "defer:clipboard-file\n") {
                    std::string msg;
                    reply = logi::flow::cli::sendClipboardFileControlFrames(
                        sock, sessionKeyId, sessionKey, localHostName, clipboardState, tokens, &msg);
                    if (logi::flow::cli::startsWith(reply, "ok"))
                        out << "control " << msg << "\n";
                } else if (replyStr == "defer:clipboard\n") {
                    std::string msg;
                    reply = logi::flow::cli::sendClipboardControlFrames(sock, sessionKeyId, sessionKey, localHostName,
                                                                        clipboardState, tokens, &msg);
                    if (logi::flow::cli::startsWith(reply, "ok"))
                        out << "control " << msg << "\n";
                }
            }
            return reply;
    });
}

}  // namespace logi::flow::cli
