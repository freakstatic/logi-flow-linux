
#include "logi/flow/cli/PreSessionControlHandler.hpp"

#include "logi/flow/cli/CliClipboard.hpp"
#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/CliSettings.hpp"
#include "logi/flow/cli/SocketUtil.hpp"

#include <sys/socket.h>

#include <algorithm>
#include <optional>

namespace logi::flow::cli {

using logi::flow::lib::flowSlotFromLocalChannel;
using logi::flow::lib::makeInitiateFlowDeviceDataFrame;

void PreSessionControlHandler::process() {
    if (!controlEnabled)
        return;
    controlInput.process(controlFd, [&](const std::string& request) {
        const std::string req = logi::flow::cli::trim(request);
        logi::flow::cli::Args tokens = logi::flow::cli::splitWhitespace(req);
        Bytes reply = dispatcher.handleServerControl(
            tokens, outSessionActive, readiness.ready(), outPeerHostName, outPeerChannelKnown,
            outPeerChannelSt, outSessionFrames, outSessionKeyId, [&]() {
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
                std::string policyError;
                const auto policy = parseHidSwitchPolicy(tokens, &policyError);
                if (!policy)
                    return Bytes("error " + policyError + "\n");
                if (outSessionSockFd < 0 || outSessionKeyId.empty() || outSessionKey.empty())
                    return Bytes("error no active Flow session\n");
                int count = std::clamp(*countParsed, 1, 10);
                if (!readiness.ownerHandshakeObserved()) {
                    OutboundSessionState::PendingSwitchRequest request;
                    request.direction = direction;
                    request.position = float(posParsed.value());
                    request.count = count;
                    request.adaptiveRetry = adaptiveRetry;
                    request.hidPolicy = *policy;
                    outPendingHidPolicy = *policy;
                    outPendingSwitchRequest = request;
                    out << "control queued InitiateFlowPacket direction=" << std::to_string(direction)
                        << " pos=" << logi::flow::cli::fmtFloat(posParsed.value()) << " count=" << std::to_string(count)
                        << " until peer owner/heartbeat\n";
                    return Bytes("ok switch queued; waiting for peer owner/heartbeat\n");
                }
                OutboundSessionState::PendingSwitchRequest request;
                request.direction = direction;
                request.position = float(posParsed.value());
                request.count = count;
                request.adaptiveRetry = adaptiveRetry;
                request.hidPolicy = *policy;
                outPendingHidPolicy = *policy;
                std::string error2;
                const int sendCount = adaptiveRetry ? 1 : count;
                bool optimisticSwitchQueued = false;
                for (int i = 0; i < sendCount; ++i) {
                    Bytes frame = makeInitiateFlowDeviceDataFrame(
                        flowSlotFromLocalChannel(std::uint32_t(localChannel)), direction, float(posParsed.value()),
                        bootstrapKeyId, bootstrapKey, outSessionKeyId, outSessionKey, &error2);
                    if (frame.empty())
                        return Bytes("error InitiateFlow build/encrypt: " + error2 + "\n");
                    if (!logi::flow::cli::writeAll(outSessionSockFd, frame))
                        return Bytes("error InitiateFlow write failed\n");
                    if (!optimisticSwitchQueued && optimisticSwitchToPeerSlot) {
                        optimisticSwitchToPeerSlot(*policy);
                        optimisticSwitchQueued = true;
                    }
                }
                outPendingInitiateFlow = true;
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
                                  " pos=" + logi::flow::cli::fmtFloat(posParsed.value()) +
                                  " count=" + std::to_string(sendCount) + (adaptiveRetry ? " adaptive-retry=1" : "") +
                                  " channel=" + std::to_string(flowSlotFromLocalChannel(std::uint32_t(localChannel)));
                out << "control " << msg
                    << "; local HID policy applied; awaiting peer SetCurrentHost confirmation\n";
                return Bytes("ok switch requested direction=" + std::to_string(direction) +
                             " pos=" + logi::flow::cli::fmtFloat(posParsed.value()) +
                             " count=" + std::to_string(sendCount) + (adaptiveRetry ? " adaptive-retry=1" : "") + "\n");
            },
            [&](std::string* message) {
                if (!outSessionActive || !outPeerChannelKnown || outSessionSockFd < 0)
                    return false;
                const std::uint32_t counter = outLastSettingsCounterSt + 1;
                const bool sent = sendPeerRemoveFromFlowControlFrame(
                    outSessionSockFd, outSessionKeyId, outSessionKey, std::uint32_t(localChannel), outPeerChannelSt,
                    counter, bootstrapKeyId, bootstrapKey, keyboardLinkTail, message);
                if (sent)
                    outLastSettingsCounterSt = counter;
                return sent;
            });
        std::string replyStr(reply.begin(), reply.end());
        if (logi::flow::cli::startsWith(replyStr, "defer:unpair")) {
            outUnpairRequested = true;
            readiness.remove();
            if (outSessionSockFd >= 0)
                shutdown(outSessionSockFd, SHUT_WR);
            outSessionActive = false;
            outPendingInitiateFlow = false;
            outPendingSwitchRequest.reset();
            reply = Bytes("ok local peer state cleared; remote removal unconfirmed\n");
        } else if (logi::flow::cli::startsWith(replyStr, "defer:disable") ||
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
                    localKeyboardChannel, outPeerHostName, outPeerChannelSt, outPeerKeyboardChannel, responseCounter, enable,
                    true, bootstrapKeyId, bootstrapKey, keyboardLinkTail, &msg);
                if (logi::flow::cli::startsWith(reply, "ok")) {
                    peerState.enabled = enable;
                    const bool persisted = saveKnownPeerState(peerState);
                    outLastSettingsCounterSt = responseCounter;
                    out << "control outbound " << (enable ? "enable" : "disable") << ": " << msg << "\n";
                    if (!persisted)
                        reply = Bytes("error peer Settings sent but failed to persist peer state; runtime setting applied\n");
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
                    localKeyboardChannel, outPeerHostName, outPeerChannelSt, outPeerKeyboardChannel, responseCounter,
                    peerState.enabled, true, bootstrapKeyId, bootstrapKey, keyboardLinkTail, &msg);
                if (logi::flow::cli::startsWith(reply, "ok")) {
                    outLastSettingsCounterSt = responseCounter;
                    out << "control outbound refresh-devices: " << msg << "\n";
                    reply = Bytes("ok devices reloaded and outbound SettingsPacket sent\n");
                }
            }
        } else if (replyStr == "defer:clipboard-file\n") {
            std::string msg;
            reply = logi::flow::cli::sendClipboardFileControlFrames(
                outSessionSockFd, outSessionKeyId, outSessionKey, localHostName, clipboardState, tokens, &msg);
            if (logi::flow::cli::startsWith(reply, "ok"))
                out << "control " << msg << "\n";
        } else if (replyStr == "defer:clipboard\n") {
            std::string msg;
            reply = logi::flow::cli::sendClipboardControlFrames(outSessionSockFd, outSessionKeyId, outSessionKey,
                                                                localHostName, clipboardState, tokens, &msg);
            if (logi::flow::cli::startsWith(reply, "ok"))
                out << "control " << msg << "\n";
        }
        return reply;
    });
}

}  // namespace logi::flow::cli
