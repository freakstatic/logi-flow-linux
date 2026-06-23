
#include "logi/flow/cli/PreSessionControlHandler.hpp"

#include "logi/flow/cli/CliClipboard.hpp"
#include "logi/flow/cli/CliCommon.hpp"  // tokenValue, parseInt, parseDouble, fmtFloat, parseDirectionValue, kControlClientRecvTimeoutMs
#include "logi/flow/cli/CliSettings.hpp"
#include "logi/flow/cli/SocketUtil.hpp"  // acceptPending, fdReadable, recv

#include <sys/socket.h>  // recv

#include <algorithm>
#include <array>
#include <cstring>  // errno
#include <optional>

namespace logi::flow::cli {

using logi::flow::lib::flowSlotFromLocalChannel;
using logi::flow::lib::makeInitiateFlowDeviceDataFrame;

namespace {
// Daemon-local timeout (ms) used only by PreSessionControlHandler.
constexpr std::int64_t kControlClientRecvTimeoutMs = 2000;
}  // namespace

void PreSessionControlHandler::process() {
    if (!controlEnabled)
        return;
    logi::flow::cli::UniqueFd client(logi::flow::cli::acceptPending(controlFd));
    if (!client)
        return;
    if (logi::flow::cli::fdReadable(client.get(), int(kControlClientRecvTimeoutMs))) {
        std::array<char, 4096> buf{};
        ssize_t n = recv(client.get(), buf.data(), buf.size(), 0);
        std::string req = n > 0 ? logi::flow::cli::trim(std::string(buf.data(), static_cast<std::size_t>(n))) : "";
        logi::flow::cli::Args tokens = logi::flow::cli::splitWhitespace(req);
        Bytes reply = dispatcher.handleServerControl(
            tokens, outSessionActive, outPeerHostName, outPeerChannelKnown, outPeerChannelSt, outSessionFrames,
            outSessionKeyId, [&]() {
                std::string directionValue = logi::flow::cli::tokenValue(tokens, "direction");
                std::string posValue = logi::flow::cli::tokenValue(tokens, "pos");
                std::string countValue = logi::flow::cli::tokenValue(tokens, "count");
                std::uint32_t direction = 0;
                const bool adaptiveRetry = countValue.empty();
                auto posParsed =
                    posValue.empty() ? std::optional<double>(0.55) : logi::flow::cli::parseDouble(posValue);
                auto countParsed = countValue.empty() ? std::optional<int>(1) : logi::flow::cli::parseInt(countValue);
                if (directionValue.empty() || !logi::flow::cli::parseDirectionValue(directionValue, &direction))
                    return Bytes("error invalid direction; use 0|1|forward|reverse|left|right\n");
                if (!posParsed || *posParsed < 0.0 || *posParsed > 1.0)
                    return Bytes("error invalid pos; use 0.0..1.0\n");
                if (!countParsed || *countParsed <= 0 || *countParsed > 10)
                    return Bytes("error invalid count; use 1..10\n");
                if (outSessionSockFd < 0 || outSessionKeyId.empty() || outSessionKey.empty())
                    return Bytes("error no active Flow session\n");
                int count = std::clamp(*countParsed, 1, 10);
                if (!outSwitchReady) {
                    OutboundSessionState::PendingSwitchRequest request;
                    request.direction = direction;
                    request.position = float(posParsed.value());
                    request.count = count;
                    request.adaptiveRetry = adaptiveRetry;
                    outPendingSwitchRequest = request;
                    out << "control queued InitiateFlowPacket direction=" << std::to_string(direction)
                        << " pos=" << logi::flow::cli::fmtFloat(posParsed.value()) << " count=" << std::to_string(count)
                        << " until outbound session is ready\n";
                    return Bytes("ok switch queued; waiting for peer owner/heartbeat\n");
                }
                OutboundSessionState::PendingSwitchRequest request;
                request.direction = direction;
                request.position = float(posParsed.value());
                request.count = count;
                request.adaptiveRetry = adaptiveRetry;
                std::string error2;
                const int sendCount = adaptiveRetry ? 1 : count;
                bool optimisticSwitchQueued = false;
                for (int i = 0; i < sendCount; ++i) {
                    Bytes frame = makeInitiateFlowDeviceDataFrame(
                        flowSlotFromLocalChannel(std::uint32_t(localChannel)), direction, float(posParsed.value()),
                        bootstrapKeyId, bootstrapKey, outSessionKeyId, outSessionKey, &error2);
                    if (frame.empty())
                        return Bytes("error InitiateFlow build/encrypt: " + error2 + "\n");
                    if (logi::flow::cli::writeAll(outSessionSockFd, frame) <= 0)
                        return Bytes("error InitiateFlow write failed\n");
                    if (!optimisticSwitchQueued && optimisticSwitchToPeerSlot) {
                        optimisticSwitchToPeerSlot();
                        optimisticSwitchQueued = true;
                    }
                }
                if (adaptiveRetry) {
                    request.count = 1;
                    request.adaptiveRetry = false;
                    request.suppressOptimisticSwitch = true;
                    request.notBefore = Clock::now() + std::chrono::milliseconds(initiateFlowRetryMs);
                    outPendingSwitchRequest = request;
                } else {
                    outPendingSwitchRequest.reset();
                }
                std::string msg = "sent InitiateFlowPacket direction=" + std::to_string(direction) +
                                  " pos=" + logi::flow::cli::fmtFloat(posParsed.value()) + " count=" +
                                  std::to_string(sendCount) +
                                  (adaptiveRetry ? " adaptive-retry=1" : "") +
                                  " channel=" + std::to_string(flowSlotFromLocalChannel(std::uint32_t(localChannel)));
                out << "control " << msg
                    << "; queued optimistic local HID switch; awaiting peer SetCurrentHost confirmation\n";
                return Bytes("ok switch requested direction=" + std::to_string(direction) + " pos=" +
                             logi::flow::cli::fmtFloat(posParsed.value()) + " count=" +
                             std::to_string(sendCount) + (adaptiveRetry ? " adaptive-retry=1" : "") + "\n");
            });
        std::string replyStr(reply.begin(), reply.end());
        if (logi::flow::cli::startsWith(replyStr, "defer:unpair"))
            reply = Bytes("ok unpaired\n");
        else if (logi::flow::cli::startsWith(replyStr, "defer:disable") ||
                 logi::flow::cli::startsWith(replyStr, "defer:enable") ||
                 logi::flow::cli::startsWith(replyStr, "defer:peer-disable") ||
                 logi::flow::cli::startsWith(replyStr, "defer:peer-enable")) {
            bool enable = logi::flow::cli::startsWith(replyStr, "defer:enable") ||
                          logi::flow::cli::startsWith(replyStr, "defer:peer-enable");
            std::string counterValue = logi::flow::cli::tokenValue(tokens, "counter");
            auto counterParsed = counterValue.empty() ? std::nullopt : logi::flow::cli::parseInt(counterValue);
            if (!outSessionActive || !outPeerChannelKnown || outSessionSockFd < 0 || outSessionKeyId.empty() ||
                outSessionKey.empty())
                reply = Bytes("error no active outbound Flow session with known peer\n");
            else if (!counterParsed && outLastSettingsCounterSt == 0)
                reply = Bytes("error outbound settings counter unknown; pass counter=N\n");
            else {
                std::uint32_t responseCounter =
                    counterParsed ? std::uint32_t(*counterParsed) : std::uint32_t(outLastSettingsCounterSt + 1);
                std::string msg;
                reply = logi::flow::cli::sendPeerSettingsControlFrame(
                    outSessionSockFd, outSessionKeyId, outSessionKey, localHostName, std::uint32_t(localChannel),
                    localKeyboardChannel, outPeerHostName, outPeerChannelSt, outPeerChannelSt, responseCounter, enable,
                    true, bootstrapKeyId, bootstrapKey, keyboardLinkTail, &msg);
                if (logi::flow::cli::startsWith(reply, "ok")) {
                    peerState.enabled = enable;
                    saveKnownPeerState(peerState);
                    outLastSettingsCounterSt = responseCounter;
                    out << "control outbound " << (enable ? "enable" : "disable") << ": " << msg << "\n";
                }
            }
        } else if (logi::flow::cli::startsWith(replyStr, "defer:refresh-devices")) {
            if (!outSessionActive || !outPeerChannelKnown || outSessionSockFd < 0 || outSessionKeyId.empty() ||
                outSessionKey.empty()) {
                reply = Bytes("error no active outbound Flow session with known peer\n");
            } else {
                const std::uint32_t responseCounter = std::uint32_t(outLastSettingsCounterSt + 1);
                std::string msg;
                reply = logi::flow::cli::sendPeerSettingsControlFrame(
                    outSessionSockFd, outSessionKeyId, outSessionKey, localHostName, std::uint32_t(localChannel),
                    localKeyboardChannel, outPeerHostName, outPeerChannelSt, outPeerChannelSt, responseCounter,
                    peerState.enabled, true, bootstrapKeyId, bootstrapKey, keyboardLinkTail, &msg);
                if (logi::flow::cli::startsWith(reply, "ok")) {
                    outLastSettingsCounterSt = responseCounter;
                    out << "control outbound refresh-devices: " << msg << "\n";
                    reply = Bytes("ok devices reloaded and outbound SettingsPacket sent\n");
                }
            }
        } else if (logi::flow::cli::startsWith(replyStr, "defer:clipboard")) {
            std::string msg;
            reply = logi::flow::cli::sendClipboardControlFrames(outSessionSockFd, outSessionKeyId, outSessionKey,
                                                                std::uint32_t(localChannel), localHostName,
                                                                bootstrapKeyId, bootstrapKey, clipboardState, tokens,
                                                                &msg);
            if (logi::flow::cli::startsWith(reply, "ok"))
                out << "control " << msg << "\n";
        }
        (void)logi::flow::cli::writeAll(client.get(), reply);
    }
}

}  // namespace logi::flow::cli
