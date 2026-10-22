
#include "logi/flow/cli/OutboundHandshakeRunner.hpp"

#include "logi/flow/cli/CliClipboard.hpp"
#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/CliServeConfig.hpp"
#include "logi/flow/cli/ClipboardSession.hpp"
#include "logi/flow/cli/ClipboardSessionScope.hpp"
#include "logi/flow/cli/SessionSettings.hpp"
#include "logi/flow/cli/SocketUtil.hpp"
#include "logi/flow/lib/FlowProtocol.hpp"
#include "logi/flow/lib/GlobalDataReassembler.hpp"
#include "logi/flow/lib/PlaintextPacket.hpp"

#include <sys/socket.h>

#include <algorithm>
#include <array>
#include <cerrno>

namespace logi::flow::cli {
namespace {

using logi::flow::cli::Clock;
using logi::flow::cli::connectTcp;
using logi::flow::cli::elapsedMs;
using logi::flow::cli::fdReadable;
using logi::flow::cli::left;
using logi::flow::cli::setNonblock;
using logi::flow::cli::UniqueFd;
using logi::flow::cli::writeAll;
using logi::flow::lib::classifyClipboardPacket;
using logi::flow::lib::decryptAesGcm;
using logi::flow::lib::decryptInnerDeviceData;
using logi::flow::lib::deriveFromSecretAndSalt;
using logi::flow::lib::deriveX25519SharedSecret;
using logi::flow::lib::extractClientHandshakeMaterial;
using logi::flow::lib::extractDeviceDataSettingsTail;
using logi::flow::lib::flowSlotFromLocalChannel;
using logi::flow::lib::makeClientConnectDeviceDataFrame;
using logi::flow::lib::makeClientHelloFrame;
using logi::flow::lib::makeGlobalSetOwnerFrame;
using logi::flow::lib::makeHeartbeatEchoFrame;
using logi::flow::lib::makeInitiateFlowDeviceDataFrame;
using logi::flow::lib::makePeerClientHelloMaterial;
using logi::flow::lib::makePromoteConnectionFrame;
using logi::flow::lib::makeSetCurrentHostDeviceDataFrame;
using logi::flow::lib::makeSettingsDeviceDataFrame;
using logi::flow::lib::makeSettingsDeviceDataFrameFromTemplateRows;
using logi::flow::lib::parseDeviceConnectPayload;
using logi::flow::lib::parseMarconiFrame;
using logi::flow::lib::parsePlaintextFarsPacket;
using logi::flow::lib::parseSettingsRows;
using logi::flow::lib::readU32BeAt;
using logi::flow::lib::settingsCounterFromPayload;
using logi::flow::lib::takeOneFrame;

std::string hexPreview(const Bytes& bytes, std::size_t maxBytes = 256) {
    if (bytes.empty())
        return {};
    const std::size_t previewBytes = std::min(maxBytes, bytes.size());
    std::string hex = logi::flow::lib::bytesToHex(bytes.substr(0, previewBytes));
    if (previewBytes < bytes.size())
        hex += "...";
    return hex;
}

}  // namespace

std::uint32_t OutboundHandshakeRunner::localFlowSlot() const noexcept {
    return flowSlotFromLocalChannel(std::uint32_t(context_.localChannel));
}

bool OutboundHandshakeRunner::udpReadable() const {
    return (context_.udpFd >= 0 && fdReadable(context_.udpFd, int(context_.outboundUdpPollMs))) ||
           (context_.udpPeerFd >= 0 && fdReadable(context_.udpPeerFd, int(context_.outboundUdpPollMs)));
}

int OutboundHandshakeRunner::run(const std::string& targetIp) {
    auto& ctx = context_;
    auto& out = ctx.out;
    auto& err = ctx.err;
    auto& peerState = ctx.peerState;
    auto& adState = ctx.adState;
    auto& outboundSession = ctx.outboundSession;
    auto& preSessionControl = ctx.preSessionControl;
    auto& presence = ctx.presence;
    auto& discovery = ctx.discovery;
    auto& peerFlow = ctx.peerFlow;
    auto& hidSwitcher = ctx.hidSwitcher;
    auto& clipboardState = ctx.clipboardState;
    const int localChannel = ctx.localChannel;
    const std::uint32_t& localKeyboardChannel = ctx.localKeyboardChannel;
    const Bytes& configuredKeyboardLinkTail = ctx.keyboardLinkTail;
    auto& reconnectEnabled = ctx.reconnectEnabled;
    auto& savedPeerPresenceEnabled = ctx.savedPeerPresenceEnabled;
    auto& savedPeerReconnectEnabled = ctx.savedPeerReconnectEnabled;
    auto& postRemovePairingSessionActive = ctx.postRemovePairingSessionActive;
    auto& advertisePeerAddress = ctx.advertisePeerAddress;
    auto& pendingOutboundPeer = ctx.pendingOutboundPeer;
    auto& queuedSavedPeerOutbound = ctx.queuedSavedPeerOutbound;
    auto& error = ctx.error;
    const auto& runForever = ctx.runForever;
    const auto& noReconnect = ctx.noReconnect;
    const auto& localHostName = ctx.localHostName;
    const auto& stateFile = ctx.stateFile;
    const auto& lastPeerFile = ctx.lastPeerFile;
    const auto& removeGuardFile = ctx.removeGuardFile;
    const auto& bootstrapKeyId = ctx.bootstrapKeyId;
    const auto& bootstrapKey = ctx.bootstrapKey;
    const auto& daemonStart = ctx.daemonStart;
    auto& saveKnownPeerState = ctx.saveKnownPeerState;

    out << "trying outbound connection to " << targetIp << ":" << cli::kFlowTunnelPort << "\n";
    const bool outSavedReconnect =
        peerState.valid && !adState.pairingAdvertiseActive(daemonStart) && targetIp == peerState.peerAddress;
    outboundSession.clear();
    hidSwitcher.cancelPendingSwitches();
    hidSwitcher.setPeerKeyboardChannel(lib::unsetSettingsKeyboardChannel());
    outboundSession.readiness.reset(outSavedReconnect ? SessionReadiness::Mode::OutboundSaved
                                                    : SessionReadiness::Mode::OutboundPairing);
    outboundSession.lastPaired = false;

    UniqueFd outSock(connectTcp(targetIp, cli::kFlowTunnelPort, int(ctx.outboundTcpConnectMs), err));
    if (!outSock) {
        out << "outbound connect failed\n";
        return 0;
    }

    int outSockFd = outSock.get();
    setNonblock(outSockFd);
    int outFrames = 0;

    auto clientHello = makePeerClientHelloMaterial(localHostName, &error);
    if (clientHello.clientHelloBody.empty()) {
        err << "outbound ClientHello build failed: " << error << "\n";
        return outFrames;
    }

    Bytes outClientObject;
    if (!extractClientHandshakeMaterial(clientHello.clientHelloBody, nullptr, nullptr, &outClientObject, &error) ||
        outClientObject.empty()) {
        err << "outbound ClientHello material extract failed: " << error << "\n";
        return outFrames;
    }

    Bytes clientHelloFrame = makeClientHelloFrame(clientHello.clientHelloBody, bootstrapKeyId, bootstrapKey, &error);
    if (!writeAll(outSockFd, clientHelloFrame)) {
        err << "outbound ClientHello write failed\n";
        return outFrames;
    }

    out << "sent ClientHello outbound\n";

    Bytes outBuffer;
    bool outConnected = true;
    AsyncSessionWriter sessionWriter(outSockFd);
    ClipboardSessionScope clipboardScope(clipboardState);
    lib::GlobalDataReassembler globalData;
    auto outStart = Clock::now();
    std::optional<Clock::time_point> partialFrameSince;
    outboundSession.peerHostName = peerState.valid ? peerState.peerHostName : std::string{};
    std::uint32_t outPeerChannel = peerState.valid ? peerState.peerChannel : 0;
    std::uint32_t outLastSettingsCounter = 0;
    int outSettingsReplyCount = 0;
    bool outSentPostRemoveInitialSettings = false;
    bool outPairingSettingsComplete = false;
    bool outSentPostRemoveHeartbeatOwner = false;
    bool outSentPostRemoveInitiateFlow = false;
    peerFlow.ownership.beginSession();
    bool outSawRemoveFromFlow = false;
    bool outReturnToMainLoop = false;
    PersistedPeerState pendingPeerState;
    bool pendingPeerStateValid = false;
    auto commitPendingPeerState = [&](std::uint32_t settingsCounter) {
        if (!pendingPeerStateValid)
            return peerState.valid && peerState.confirmed;
        auto confirmedPeer = pendingPeerState;
        confirmedPeer.confirmed = true;
        confirmedPeer.settingsCounter = settingsCounter;
        if (!saveKnownPeerState(confirmedPeer))
            return false;
        peerState = confirmedPeer;
        pendingPeerStateValid = false;
        out << "saved finalized outbound peer " << peerState.peerHostName << "@" << peerState.peerAddress << "\n";
        return true;
    };
    auto refreshOutboundUnpairReadiness = [&]() {
        outboundSession.readiness.refresh(outboundSession.active, peerState, outboundSession.peerChannelKnown);
    };
    const bool outPairingAfterRemove = adState.pairingAdvertiseActive(daemonStart) && adState.pairAdvertiseAfterRemove;
    const auto settingsMode = outSavedReconnect ? OutboundSettingsMode::SavedReconnect
        : (outPairingAfterRemove ? OutboundSettingsMode::PostRemovePairing : OutboundSettingsMode::FreshPairing);
    if (outPairingAfterRemove)
        postRemovePairingSessionActive = true;
    Bytes outLastHandledSettingsPayload;
    bool& pendingOutboundInitiateFlow = outboundSession.pendingInitiateFlow;
    struct PendingOutboundSwitchRetry {
        std::uint32_t direction = 0;
        float position = 0.55f;
        logi::flow::cli::Clock::time_point dueAt{};
    };
    std::optional<PendingOutboundSwitchRetry> pendingOutboundSwitchRetry;
    auto sendOutboundInitiateFlowFrame = [&](std::uint32_t direction, float position, const char* errorPrefix) {
        std::string switchError;
        Bytes frame =
            makeInitiateFlowDeviceDataFrame(localFlowSlot(), direction, position, bootstrapKeyId, bootstrapKey,
                                            outboundSession.sessionKeyId, outboundSession.sessionKey, &switchError);
        if (frame.empty()) {
            err << errorPrefix << " build/encrypt failed: " << switchError << "\n";
            return false;
        }
        if (!writeAll(outSockFd, frame)) {
            err << errorPrefix << " write failed\n";
            return false;
        }
        return true;
    };
    auto flushPendingSwitchIfReady = [&]() {
        if (!preSessionControl.dispatcher.flowServiceEnabled || !peerState.enabled) {
            outboundSession.pendingSwitchRequest.reset();
            pendingOutboundSwitchRetry.reset();
            pendingOutboundInitiateFlow = false;
            return;
        }
        if (!outboundSession.readiness.ownerHandshakeObserved() || !outboundSession.pendingSwitchRequest.has_value())
            return;
        const auto request = outboundSession.pendingSwitchRequest.value();
        if (request.notBefore.has_value() && Clock::now() < request.notBefore.value())
            return;
        pendingOutboundSwitchRetry.reset();
        pendingOutboundInitiateFlow = false;
        outboundSession.pendingHidPolicy = request.hidPolicy;
        bool optimisticSwitchQueued = false;
        for (int i = 0; i < request.count; ++i) {
            const char* errorPrefix = (i == 0) ? "queued outbound InitiateFlow" : "queued outbound InitiateFlow retry";
            if (!sendOutboundInitiateFlowFrame(request.direction, request.position, errorPrefix))
                return;
            if (!request.suppressOptimisticSwitch && !optimisticSwitchQueued && outboundSession.peerChannelKnown) {
                hidSwitcher.switchLocalHidToFlowChannel(outboundSession.peerChannel, "outbound local optimistic", true,
                                                       request.hidPolicy);
                optimisticSwitchQueued = true;
            }
            if (request.adaptiveRetry)
                break;
        }
        pendingOutboundInitiateFlow = true;
        if (request.adaptiveRetry) {
            pendingOutboundSwitchRetry =
                PendingOutboundSwitchRetry{.direction = request.direction,
                                           .position = request.position,
                                           .dueAt = Clock::now() + std::chrono::milliseconds(ctx.initiateFlowRetryMs)};
        }
        out << "flushed queued outbound InitiateFlowPacket direction=" << request.direction
            << " pos=" << request.position << " count=" << request.count
            << (request.adaptiveRetry ? " adaptive-retry=1" : "") << "\n";
        outboundSession.pendingSwitchRequest.reset();
    };

    auto outHeartbeatTime = Clock::now();
    while (outConnected && !outReturnToMainLoop &&
           (runForever || elapsedMs(outStart) < ctx.outboundHandshakeTimeoutMs)) {
        hidSwitcher.setEnabled(preSessionControl.dispatcher.flowServiceEnabled && peerState.enabled);
        if ((!outboundSession.peerChannelKnown && elapsedMs(outStart) >= ctx.outboundHandshakeTimeoutMs) ||
            (partialFrameSince && elapsedMs(*partialFrameSince) >= 30000)) {
            err << "outbound Flow handshake/partial frame timed out\n";
            outConnected = false;
            break;
        }
        if (!serviceClipboardSession(outSockFd, outboundSession.sessionKeyId, outboundSession.sessionKey,
                                      localHostName, clipboardState, err) || !sessionWriter.flush()) {
            outConnected = false;
            break;
        }
        bool ownerAnnounced = false;
        if (!hidSwitcher.serviceOwnership(peerFlow.ownership,
                SessionReadiness::paired(peerState) && peerState.enabled &&
                    (outSavedReconnect ? outSettingsReplyCount > 0 : outboundSession.readiness.settingsFinalized()),
                localFlowSlot(), outSockFd, localHostName, outboundSession.sessionKeyId,
                outboundSession.sessionKey, &ownerAnnounced, err)) {
            outConnected = false;
            break;
        }
        preSessionControl.process();
        if (outboundSession.unpairRequested) {
            outConnected = false;
            break;
        }
        flushPendingSwitchIfReady();
        int flowWaitMs = std::min(int(ctx.flowSocketReadMs), hidSwitcher.ownershipPollMs());
        if (sessionWriter.pending())
            flowWaitMs = std::min(flowWaitMs, 5);
        if (pendingOutboundSwitchRetry.has_value()) {
            const auto remaining =
                std::chrono::duration_cast<std::chrono::milliseconds>(pendingOutboundSwitchRetry->dueAt - Clock::now())
                    .count();
            flowWaitMs = std::max(0, std::min(flowWaitMs, int(remaining)));
        }
        if (!fdReadable(outSockFd, flowWaitMs)) {
            if (pendingOutboundSwitchRetry.has_value() && Clock::now() >= pendingOutboundSwitchRetry->dueAt &&
                pendingOutboundInitiateFlow) {
                const auto retry = pendingOutboundSwitchRetry.value();
                if (sendOutboundInitiateFlowFrame(retry.direction, retry.position,
                                                  "adaptive outbound InitiateFlow retry"))
                    out << "sent adaptive outbound InitiateFlow retry direction=" << retry.direction
                        << " pos=" << retry.position << "\n";
                pendingOutboundSwitchRetry.reset();
            }
            if (adState.advertisingActive(daemonStart))
                presence.broadcast();
            if (udpReadable())
                discovery.drain();
            // Windows closes the session when we initiate the first outbound heartbeat.
            // Stay passive here and only echo peer HeartbeatPacket frames when received.
            (void)outHeartbeatTime;
            preSessionControl.process();
            if (outboundSession.unpairRequested) {
                outConnected = false;
                break;
            }
            continue;
        }

        std::array<char, 8192> obuf{};
        ssize_t on = recv(outSockFd, obuf.data(), obuf.size(), 0);
        if (on < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (udpReadable())
                discovery.drain();
            preSessionControl.process();
            if (outboundSession.unpairRequested) {
                outConnected = false;
                break;
            }
            continue;
        }
        if (on <= 0) {
            if (!outBuffer.empty()) {
                out << "outbound socket closed with pending undecoded bytes=" << outBuffer.size()
                    << " hexPreview=" << hexPreview(outBuffer) << "\n";
            }
            outConnected = false;
            break;
        }

        out << "outbound recv " << on << " bytes\n";
        outBuffer.append(obuf.data(), std::size_t(on));
        if (!partialFrameSince)
            partialFrameSince = Clock::now();
        Bytes orawFrame;
        while (outConnected) {
            const auto frameStatus = lib::readOneFrame(&outBuffer, &orawFrame);
            if (frameStatus == lib::FrameReadStatus::Invalid) {
                err << "invalid or oversized outbound Flow frame\n";
                outConnected = false;
                break;
            }
            if (frameStatus == lib::FrameReadStatus::Incomplete)
                break;
            partialFrameSince = outBuffer.empty() ? std::nullopt : std::optional(Clock::now());
            Frame oframe;
            if (!parseMarconiFrame(orawFrame, &oframe, &error))
                continue;

            if (oframe.keyId == bootstrapKeyId) {
                Bytes opt;
                if (!decryptAesGcm(oframe, bootstrapKey, &opt, &error)) {
                    err << "outbound: bootstrap decrypt failed: " << error << "\n";
                    continue;
                }

                auto plainPacket = parsePlaintextFarsPacket(opt);
                const Bytes& obody = plainPacket.body;
                const auto& oklass = plainPacket.klass();

                if (oklass == "ServerHelloPacket" && outboundSession.sessionKeyId.empty()) {
                    Bytes srvPub;
                    Bytes outServerObject;
                    Bytes extractedSessionKeyId;
                    (void)extractClientHandshakeMaterial(obody, &srvPub, &extractedSessionKeyId, &outServerObject,
                                                         &error);
                    outboundSession.sessionKeyId = std::move(extractedSessionKeyId);
                    if (srvPub.empty() || outServerObject.empty()) {
                        err << "outbound: failed to extract ServerHello: " << error << "\n";
                        outConnected = false;
                        break;
                    }

                    Bytes secret = deriveX25519SharedSecret(clientHello.privateKey, srvPub, &error);
                    if (secret.size() != 32) {
                        err << "outbound: failed to derive session key\n";
                        outConnected = false;
                        break;
                    }

                    Bytes salt(1, '\x01');
                    salt += outClientObject;
                    salt += outServerObject;
                    outboundSession.sessionKey = deriveFromSecretAndSalt(secret, salt, 32, 1, "SHA512", &error);
                    if (outboundSession.sessionKey.size() != 32) {
                        err << "outbound: failed to derive wrapped session key: " << error << "\n";
                        outConnected = false;
                        break;
                    }
                    outboundSession.sockFd = outSockFd;
                    outboundSession.active = true;
                    outboundSession.frames = outFrames;
                    // Real Windows flow: ClientHello -> ServerHello -> PromoteConnection (bootstrap),
                    // then first-session-key DeviceData. No ClientKeyExchange before first data.
                    {
                        const Bytes promoteFrame =
                            makePromoteConnectionFrame(localHostName, bootstrapKeyId, bootstrapKey, &error);
                        if (promoteFrame.empty())
                            err << "outbound PromoteConnection build failed: " << error << "\n";
                        else {
                            if (writeAll(outSockFd, promoteFrame))
                                out << "sent PromoteConnection outbound frame=" << promoteFrame.size() << "\n";
                            else
                                err << "outbound PromoteConnection write failed\n";
                        }
                    }
                    // DeviceData(ClientDeviceConnect) first, matching captured .172 -> .27 pairing.
                    {
                        const Bytes clientConnectFrame = makeClientConnectDeviceDataFrame(
                            localHostName, localFlowSlot(), bootstrapKeyId, bootstrapKey, outboundSession.sessionKeyId,
                            outboundSession.sessionKey, &error);
                        out << "outbound ClientDeviceConnect frame=" << clientConnectFrame.size() << " bytes\n";
                        if (!clientConnectFrame.empty()) {
                            if (writeAll(outSockFd, clientConnectFrame))
                                out << "sent outbound DeviceData(ClientDeviceConnect)\n";
                            else
                                err << "outbound ClientDeviceConnect write failed\n";
                        }
                    }
                    // Keep startup minimal. Settled .56 captures show the initiator sends only
                    // DeviceData(ClientDeviceConnect) here, then waits for the peer
                    // DeviceData(SettingsPacket) before replying with exactly one corrected
                    // SettingsPacket.
                }
                continue;
            }

            if (!outboundSession.sessionKeyId.empty() && oframe.keyId == outboundSession.sessionKeyId) {
                Bytes opt;
                if (!decryptAesGcm(oframe, outboundSession.sessionKey, &opt, &error))
                    continue;

                ++outFrames;
                auto plainPacket = parsePlaintextFarsPacket(opt);
                const Bytes& obody = plainPacket.body;
                const auto& oklass = plainPacket.klass();
                const auto& opayload = plainPacket.payload();
                out << "outbound session " << oklass << " bytes=" << opt.size() << "\n";
                if (oklass == "DeviceDataPacket") {
                    std::string innerClass;
                    Bytes innerPayload;
                    if (decryptInnerDeviceData(opayload, bootstrapKeyId, bootstrapKey, &innerClass, &innerPayload,
                                               &error)) {
                        out << "outbound DeviceData inner=" << innerClass << "\n";
                        if (innerClass == "ServerDeviceConnectPacket" || innerClass == "ClientDeviceConnectPacket") {
                            if (auto info = parseDeviceConnectPayload(innerPayload)) {
                                outboundSession.peerHostName = info->hostName;
                                outPeerChannel = info->channel;
                                outboundSession.peerChannelKnown = true;
                                outboundSession.peerChannel = outPeerChannel;
                                outboundSession.frames = outFrames;
                                out << "outbound peer DeviceConnect host=" << outboundSession.peerHostName
                                    << " channel=" << outPeerChannel << "\n";
                                cli::PersistedPeerState updated;
                                updated.valid = !targetIp.empty();
                                updated.peerAddress = targetIp;
                                updated.peerHostName = outboundSession.peerHostName;
                                updated.localHostName = localHostName;
                                updated.localChannel = std::uint32_t(localChannel);
                                updated.peerChannel = outPeerChannel;
                                updated.settingsCounter = peerState.settingsCounter;
                                updated.enabled = peerState.enabled;
                                updated.confirmed = outSavedReconnect && peerState.confirmed;
                                if (outSavedReconnect) {
                                    if (saveKnownPeerState(updated)) {
                                        peerState = updated;
                                        reconnectEnabled = !noReconnect;
                                        savedPeerPresenceEnabled = true;
                                        savedPeerReconnectEnabled = !noReconnect;
                                        out << "refreshed saved outbound peer " << outboundSession.peerHostName << "@"
                                            << targetIp << " state=" << stateFile << "\n";
                                    }
                                } else {
                                    pendingPeerState = updated;
                                    pendingPeerStateValid = true;
                                    peerState = updated;
                                    reconnectEnabled = !noReconnect;
                                    savedPeerPresenceEnabled = true;
                                    savedPeerReconnectEnabled = false;
                                    if (saveKnownPeerState(updated))
                                        out << "saved provisional outbound peer " << outboundSession.peerHostName << "@"
                                            << targetIp << " pending Settings confirmation\n";
                                    else
                                        err << "failed to save provisional outbound peer state\n";
                                }
                                if (!outSentPostRemoveInitialSettings && !outSavedReconnect && outPairingAfterRemove) {
                                    std::uint32_t initialCounter =
                                        peerState.settingsCounter > 0 ? peerState.settingsCounter + 1 : 1;
                                    const std::uint32_t initialLocalKeyboardChannel = localKeyboardChannel;
                                    const std::uint32_t initialPeerKeyboardChannel = outPeerChannel;
                                    std::string errStr;
                                    Bytes frame = makeSettingsDeviceDataFrame(
                                        localHostName, std::uint32_t(localChannel), initialLocalKeyboardChannel,
                                        outboundSession.peerHostName, outPeerChannel, initialPeerKeyboardChannel,
                                        initialCounter, peerState.enabled, true, bootstrapKeyId, bootstrapKey,
                                        configuredKeyboardLinkTail, outboundSession.sessionKeyId,
                                        outboundSession.sessionKey, &errStr);
                                    if (!frame.empty()) {
                                        if (writeAll(outSockFd, frame)) {
                                            outSentPostRemoveInitialSettings = true;
                                            outLastSettingsCounter = initialCounter;
                                            outboundSession.lastSettingsCounter = initialCounter;
                                            peerState.settingsCounter = initialCounter;
                                            if (peerState.valid)
                                                saveKnownPeerState(peerState);
                                            out << "sent outbound post-remove DeviceData(SettingsPacket) counter="
                                                << initialCounter
                                                << " localKeyboardChannel=" << initialLocalKeyboardChannel
                                                << " peerKeyboardChannel=" << initialPeerKeyboardChannel << "\n";
                                            if (outPairingAfterRemove && !outSentPostRemoveInitiateFlow) {
                                                const std::uint32_t flowSlotChannel =
                                                    flowSlotFromLocalChannel(std::uint32_t(localChannel));
                                                Bytes flowFrame = makeInitiateFlowDeviceDataFrame(
                                                    flowSlotChannel, false, bootstrapKeyId, bootstrapKey,
                                                    outboundSession.sessionKeyId, outboundSession.sessionKey, &error);
                                                if (!flowFrame.empty() && writeAll(outSockFd, flowFrame)) {
                                                    outSentPostRemoveInitiateFlow = true;
                                                    out << "sent outbound DeviceData(InitiateFlowPacket) x1 after "
                                                           "post-remove initial Settings channel="
                                                        << flowSlotChannel << "\n";
                                                }
                                            }
                                        } else {
                                            err << "outbound post-remove SettingsPacket send failed: " << errStr
                                                << "\n";
                                        }
                                    } else {
                                        err << "outbound post-remove SettingsPacket build failed: " << errStr << "\n";
                                    }
                                } else if (!outSavedReconnect) {
                                    out << "waiting for outbound peer SettingsPacket before sending corrected reply\n";
                                }
                            }
                         } else if (innerClass == "SettingsPacket") {
                            if (ctx.observeKeyboardIdentity)
                                ctx.observeKeyboardIdentity(innerPayload);
                            if (innerPayload == outLastHandledSettingsPayload) {
                                out << "received duplicate outbound SettingsPacket; ignoring retransmit\n";
                                continue;
                            }
                            outLastHandledSettingsPayload = innerPayload;
                            outLastSettingsCounter = settingsCounterFromPayload(innerPayload, outLastSettingsCounter);
                            outboundSession.lastSettingsCounter = outLastSettingsCounter;
                            if (peerState.valid && outLastSettingsCounter > peerState.settingsCounter) {
                                peerState.settingsCounter = outLastSettingsCounter;
                                saveKnownPeerState(peerState);
                            }
                            out << "received outbound SettingsPacket counter=" << outLastSettingsCounter << "\n";
                            const auto settingsRows = parseSettingsRows(innerPayload);
                            const auto remoteKeyboardIdentity = lib::parseSettingsKeyboardIdentity(innerPayload);
                            const bool matchingKeyboard = remoteKeyboardIdentity &&
                                *remoteKeyboardIdentity == lib::configuredKeyboardIdentity();
                            for (const auto& row : settingsRows)
                                if (row.hostName == outboundSession.peerHostName && row.channel == outPeerChannel) {
                                    outboundSession.peerKeyboardChannel = row.keyboardChannel;
                                    hidSwitcher.setPeerKeyboardChannel(matchingKeyboard ? row.keyboardChannel
                                        : lib::unsetSettingsKeyboardChannel());
                                }
                            const Bytes outKbdLinkTail = extractDeviceDataSettingsTail(opayload, bootstrapKeyId);
                            for (const auto& row : settingsRows) {
                                out << "outbound peer Settings row host=" << row.hostName
                                    << (row.isCompact ? " (compact)" : "") << " channel=" << row.channel
                                    << " keyboardChannel=" << row.keyboardChannel << " enabled=" << int(row.enabled)
                                    << "\n";
                            }
                            if (!outKbdLinkTail.empty()) {
                                out << "captured outbound SettingsPacket keyboard-link tail bytes="
                                    << outKbdLinkTail.size() << "\n";
                            }
                            const auto settingsPlan = planOutboundSettings(
                                settingsRows,
                                {localHostName, std::uint32_t(localChannel), localKeyboardChannel,
                                 outboundSession.peerHostName, outPeerChannel},
                                outLastSettingsCounter, settingsMode, peerState.confirmed, outSettingsReplyCount);
                            const auto& reply = settingsPlan.reply;
                            if (settingsPlan.action == OutboundSettingsPlan::Action::RemoveFromFlow) {
                                outSawRemoveFromFlow = true;
                                outboundSession.readiness.remove();
                                outPairingSettingsComplete = false;
                                cli::PersistedPeerState resetState;
                                resetState.enabled = true;
                                resetState.localHostName = localHostName;
                                resetState.localChannel = std::uint32_t(localChannel);
                                const cli::PersistedPeerState removedPeerState =
                                    pendingPeerStateValid ? pendingPeerState : peerState;
                                pendingPeerStateValid = false;
                                peerState = resetState;
                                reconnectEnabled = false;
                                savedPeerPresenceEnabled = false;
                                savedPeerReconnectEnabled = false;
                                adState.pairAdvertise = false;
                                adState.pairOutboundAttempted = false;
                                adState.pairAdvertiseAfterRemove = false;
                                adState.pairAdvertiseDiscoveryOnlyUntilMs = 0;
                                adState.untilMs = 0;
                                adState.pingedBeaconSources.clear();
                                advertisePeerAddress.clear();
                                pendingOutboundPeer.clear();
                                ctx.outboundSession.unpairRequested = true;
                                queuedSavedPeerOutbound = false;
                                adState.startRemovePendingGuard(elapsedMs(daemonStart) + ctx.pairAfterRemoveTimeoutMs,
                                                                removeGuardFile, err);
                                if (removedPeerState.valid &&
                                    !logi::flow::cli::removePeerState(stateFile, removedPeerState))
                                    err << "failed to remove peer state " << stateFile << "\n";
                                if (removedPeerState.valid &&
                                    !logi::flow::cli::removePeerState(lastPeerFile, removedPeerState))
                                    err << "failed to remove last-peer state " << lastPeerFile << "\n";
                                out << "peer requested remove-from-flow; cleared paired state and stopped "
                                       "advertising and queued reconnects; next pairing requires InitiateDiscovery\n";
                                outboundSession.active = false;
                                outConnected = false;
                                break;
                            }
                            if (settingsPlan.action == OutboundSettingsPlan::Action::DeferProvisional) {
                                out << "provisional saved-peer Settings rows incomplete; pairing remains unconfirmed\n";
                                continue;
                            }
                            if (settingsPlan.action == OutboundSettingsPlan::Action::SavedReconnect) {
                                // Send a SettingsPacket reply so the peer learns our
                                // current keyboardChannel (and keyboard-link tail).
                                // Without this, the peer's Settings rows for us keep
                                // a stale keyboardChannel from a previous session.
                                if (settingsPlan.sendReply) {
                                    const auto responseCounter = reply.counter.value();
                                    std::string errStr;
                                    const Bytes& keyboardLinkTail = !configuredKeyboardLinkTail.empty()
                                                                        ? configuredKeyboardLinkTail
                                                                        : outKbdLinkTail;
                                    Bytes frame = makeSettingsDeviceDataFrameFromTemplateRows(
                                        settingsRows, localHostName, reply.localChannel.value(),
                                        reply.localKeyboardChannel.value(), outboundSession.peerHostName,
                                        reply.peerChannel.value(), reply.peerKeyboardChannel.value(),
                                        responseCounter, peerState.enabled, true, bootstrapKeyId, bootstrapKey,
                                        keyboardLinkTail, outboundSession.sessionKeyId, outboundSession.sessionKey,
                                        &errStr);
                                    if (!frame.empty() && writeAll(outSockFd, frame)) {
                                        ++outSettingsReplyCount;
                                        outLastSettingsCounter = responseCounter;
                                        outboundSession.lastSettingsCounter = responseCounter;
                                        if (peerState.valid) {
                                            auto updated = peerState;
                                            updated.settingsCounter = responseCounter;
                                            if (settingsPlan.peerRowsConfirmed)
                                                updated.confirmed = true;
                                            if (saveKnownPeerState(updated))
                                                peerState = updated;
                                            else
                                                err << "saved-peer Settings reply sent but confirmation/update was not "
                                                       "persisted; retaining previous pairing confirmation\n";
                                        }
                                        out << "saved-peer reconnect: sent DeviceData(SettingsPacket) counter="
                                            << responseCounter
                                            << " localKeyboardChannel=" << reply.localKeyboardChannel.value()
                                            << " peerKeyboardChannel=" << reply.peerKeyboardChannel.value()
                                            << "\n";
                                    } else {
                                        err << "saved-peer reconnect SettingsPacket send failed: " << errStr << "\n";
                                    }
                                }
                                // If an earlier reply was accepted but its primary
                                // snapshot failed, a later confirmed Settings update
                                // can retry the local commit without another reply.
                                if (!settingsPlan.sendReply && settingsPlan.peerRowsConfirmed && !peerState.confirmed) {
                                    auto confirmedPeer = peerState;
                                    confirmedPeer.confirmed = true;
                                    if (saveKnownPeerState(confirmedPeer))
                                        peerState = confirmedPeer;
                                    else
                                        err << "saved-peer confirmation is still not persisted\n";
                                }
                                out << "saved-peer reconnect received SettingsPacket\n";
                                // Ownership follows positive local mouse observations
                                // or peer SetOwner, not a transport/Settings refresh.
                                continue;
                            }

                            if (settingsPlan.action == OutboundSettingsPlan::Action::Defer) {
                                // During pairing some peers still emit placeholder or partial rows
                                // before the corrected Settings update arrives.
                                if (settingsRows.empty())
                                    out << "outbound peer Settings rows unparsed; deferring reply\n";
                                else
                                    out << "outbound peer Settings rows incomplete; deferring reply\n";
                            } else if (settingsPlan.action == OutboundSettingsPlan::Action::FinalizeWithoutReply) {
                                if (!commitPendingPeerState(outLastSettingsCounter)) {
                                    err << "outbound post-remove Settings confirmed but peer state could not be saved\n";
                                    continue;
                                }
                                outPairingSettingsComplete = true;
                                outboundSession.readiness.finalizeSettings();
                                refreshOutboundUnpairReadiness();
                                reconnectEnabled = !noReconnect;
                                savedPeerPresenceEnabled = true;
                                savedPeerReconnectEnabled = !noReconnect;
                                outboundSession.lastSettingsCounter = outLastSettingsCounter;
                                if (peerState.valid) {
                                    peerState.settingsCounter = outLastSettingsCounter;
                                    saveKnownPeerState(peerState);
                                }
                                outboundSession.active = true;
                                outboundSession.frames = outFrames;
                                outboundSession.peerChannelKnown = true;
                                outboundSession.peerChannel = outPeerChannel;
                                outboundSession.sockFd = outSockFd;
                                refreshOutboundUnpairReadiness();
                                out << "outbound post-remove Settings finalized by peer; accepted without Settings "
                                       "echo; returning to main loop\n";
                                outReturnToMainLoop = true;
                            } else if (settingsPlan.action == OutboundSettingsPlan::Action::Reply) {
                                const auto responseCounter = reply.counter.value();
                                std::string errStr;
                                const Bytes& keyboardLinkTail =
                                    !configuredKeyboardLinkTail.empty() ? configuredKeyboardLinkTail : outKbdLinkTail;
                                Bytes frame = makeSettingsDeviceDataFrameFromTemplateRows(
                                    settingsRows, localHostName, reply.localChannel.value(),
                                    reply.localKeyboardChannel.value(), outboundSession.peerHostName,
                                    reply.peerChannel.value(), reply.peerKeyboardChannel.value(),
                                    responseCounter, peerState.enabled, true, bootstrapKeyId, bootstrapKey,
                                    keyboardLinkTail, outboundSession.sessionKeyId, outboundSession.sessionKey,
                                    &errStr);
                                if (frame.empty() || !writeAll(outSockFd, frame)) {
                                    err << "outbound SettingsPacket send failed: " << errStr << "\n";
                                    continue;
                                }
                                ++outSettingsReplyCount;
                                outLastSettingsCounter = responseCounter;
                                outboundSession.lastSettingsCounter = responseCounter;
                                if (peerState.valid) {
                                    peerState.settingsCounter = responseCounter;
                                    saveKnownPeerState(peerState);
                                }
                                out << "building outbound Settings row host=" << localHostName
                                    << " channel=" << reply.localChannel.value()
                                    << " keyboardChannel=" << reply.localKeyboardChannel.value()
                                    << " peerHost=" << outboundSession.peerHostName
                                    << " peerChannel=" << reply.peerChannel.value()
                                    << " peerKeyboardChannel=" << reply.peerKeyboardChannel.value() << "\n";
                                outboundSession.readiness.awaitOwnerHandshake();
                                out << "sent outbound DeviceData(SettingsPacket) x1 counter=" << responseCounter
                                    << "\n";
                                outPairingSettingsComplete = true;
                                if (settingsPlan.peerRowsConfirmed) {
                                    if (!commitPendingPeerState(outLastSettingsCounter))
                                        err << "outbound Settings confirmed but peer state could not be saved\n";
                                    else
                                        outboundSession.readiness.finalizeSettings();
                                }
                                refreshOutboundUnpairReadiness();
                                reconnectEnabled = outboundSession.readiness.settingsFinalized() && !noReconnect;
                                savedPeerPresenceEnabled = outboundSession.readiness.settingsFinalized();
                                savedPeerReconnectEnabled = outboundSession.readiness.settingsFinalized() && !noReconnect;
                                if (settingsPlan.peerRowsConfirmed)
                                    out << "outbound Settings finalized paired rows; waiting for peer "
                                           "owner/heartbeat or close\n";
                                else
                                    out << "outbound Settings reply accepted as pairing completion candidate\n";
                                out << "outbound Settings reply sent; waiting for peer SetCurrentHost/owner\n";
                                out << "outbound pairing phase complete; returning to main loop\n";
                                outReturnToMainLoop = true;
                            }
                            // Do not initiate a Flow switch as part of pairing. Captured Windows pairing
                         } else if (innerClass == "InitiateFlowPacket") {
                            if (!preSessionControl.dispatcher.flowServiceEnabled || !peerState.enabled)
                                continue;
                            if (innerPayload.size() != 8) {
                                err << "ignored malformed outbound InitiateFlowPacket\n";
                                continue;
                            }
                            notePeerInitiateFlow(innerPayload, "outbound peer", &peerFlow, out);
                            pendingOutboundInitiateFlow = false;
                            pendingOutboundSwitchRetry.reset();
                            outboundSession.pendingSwitchRequest.reset();
                            hidSwitcher.cancelPendingSwitches();
                            for (int i = 0; i < 1; ++i) {
                                const Bytes frame = makeSetCurrentHostDeviceDataFrame(
                                    localFlowSlot(), bootstrapKeyId, bootstrapKey, outboundSession.sessionKeyId,
                                    outboundSession.sessionKey, &error);
                                if (frame.empty() || !writeAll(outSockFd, frame)) {
                                    err << "outbound SetCurrentHost send failed: " << error << "\n";
                                    continue;
                                }
                                out << "sent outbound DeviceData(SetCurrentHost) x1\n";
                            }
                            // The peer's InitiateFlow is the handoff signal for this host.
                            // SetCurrentHost above tells the peer which host to select; it
                            // does not switch our local keyboard, so return local HID devices
                            // to this host's slot here instead of waiting for a peer
                            // SetCurrentHost packet that may never arrive.
                            if (outboundSession.peerChannelKnown)
                                hidSwitcher.switchLocalHidToFlowChannel(outboundSession.peerChannel,
                                                                        "outbound peer InitiateFlow", false);
                        } else if (innerClass == "SetCurrentHostPacket") {
                            const bool switchToPeerSlot = pendingOutboundInitiateFlow;
                            pendingOutboundInitiateFlow = false;
                            pendingOutboundSwitchRetry.reset();
                            outboundSession.pendingSwitchRequest.reset();
                            if (switchToPeerSlot && innerPayload.size() >= 4) {
                                peerFlow.ackTarget = readU32BeAt(innerPayload, 0);
                                peerFlow.ackSeen = true;
                                ++peerFlow.ackSeq;
                                out << "outbound local InitiateFlow acknowledged targetFlowChannel="
                                    << peerFlow.ackTarget << " seq=" << peerFlow.ackSeq << "\n";
                            }
                            // Only follow the peer Easy-Switch slot when this host initiated
                            // the Flow move. If the peer initiated it, return the local HID to
                            // this host's saved slot, matching the inbound-session path.
                            hidSwitcher.switchLocalHidFromSetCurrentHost(innerPayload, "outbound peer",
                                switchToPeerSlot, switchToPeerSlot ? outboundSession.pendingHidPolicy : HidSwitchPolicy{});
                            if (switchToPeerSlot)
                                hidSwitcher.resetDedupState();
                        } else if (classifyClipboardPacket(innerClass) != lib::ClipboardPacketKind::Unknown) {
                            (void)handleClipboardPacket(outSockFd, outboundSession.sessionKeyId,
                                                        outboundSession.sessionKey, localHostName, clipboardState,
                                                        innerClass, innerPayload, out, err, "outbound");
                        }
                    } else {
                        err << "failed to decrypt outbound DeviceData inner: " << error << "\n";
                    }
                } else if (oklass == "GlobalDataPacket") {
                    auto reassembled = globalData.accept(opayload);
                    if (reassembled && reassembled.value()) {
                        const auto& globalInnerClass = reassembled.value()->inner.klass;
                        const auto& globalInnerPayload = reassembled.value()->inner.payload;
                        const auto& globalOwnerHost = reassembled.value()->ownerHostName;
                        out << "outbound GlobalData owner=" << globalOwnerHost << " inner=" << globalInnerClass << "\n";
                        if (globalInnerClass == "SetOwnerPacket") {
                            auto owner = logi::flow::lib::parseSetOwnerPayloadResult(globalInnerPayload);
                            if (owner) {
                                peerFlow.ownership.observeRemote(owner.value());
                                out << "outbound SetOwner previous=" << owner.value().previousHostName
                                    << " current=" << owner.value().currentHostName
                                    << " previousOs=" << unsigned(owner.value().previousOs)
                                    << " currentOs=" << unsigned(owner.value().currentOs) << "\n";
                            } else {
                                err << "ignored malformed outbound SetOwnerPacket: "
                                    << owner.error().message() << "\n";
                                continue;
                            }
                            outboundSession.readiness.noteOwnerHandshake();
                            refreshOutboundUnpairReadiness();
                            out << "received outbound GlobalData(SetOwnerPacket) confirmation\n";
                            if (outSavedReconnect) {
                                if (peerState.confirmed)
                                    savedPeerReconnectEnabled = false;
                                out << "outbound saved-peer owner observed; "
                                    << outboundSession.readiness.describe(outboundSession.active, peerState)
                                    << "; keeping session open\n";
                                flushPendingSwitchIfReady();
                            } else if (outPairingSettingsComplete) {
                                out << "outbound pairing owner observed; "
                                    << outboundSession.readiness.describe(outboundSession.active, peerState)
                                    << "; returning to main loop\n";
                                outReturnToMainLoop = true;
                            }
                        } else {
                            (void)handleClipboardPacket(outSockFd, outboundSession.sessionKeyId,
                                                        outboundSession.sessionKey, localHostName, clipboardState,
                                                        globalInnerClass, globalInnerPayload, out, err, "outbound");
                        }
                    } else if (!reassembled) {
                        err << "outbound GlobalData reassembly failed: " << reassembled.error().message() << "\n";
                    }
                } else if (oklass == "HeartbeatPacket") {
                    const Bytes heartbeatFrame =
                        makeHeartbeatEchoFrame(obody, outboundSession.sessionKeyId, outboundSession.sessionKey, &error);
                    if (!heartbeatFrame.empty() && writeAll(outSockFd, heartbeatFrame)) {
                        out << "echoed outbound HeartbeatPacket\n";
                        if (outPairingAfterRemove && outSentPostRemoveInitialSettings && !outPairingSettingsComplete &&
                            !outSentPostRemoveHeartbeatOwner) {
                            const Bytes globalFrame = makeGlobalSetOwnerFrame(
                                localHostName, outboundSession.sessionKeyId, outboundSession.sessionKey, &error);
                            if (!globalFrame.empty() && writeAll(outSockFd, globalFrame)) {
                                outSentPostRemoveHeartbeatOwner = true;
                                outPairingSettingsComplete = true;
                                refreshOutboundUnpairReadiness();
                                out << "sent outbound GlobalData(SetOwnerPacket self) x1 after post-remove "
                                       "heartbeat\n";
                            }
                        }
                        outboundSession.readiness.noteHeartbeatEchoed();
                        refreshOutboundUnpairReadiness();
                        outHeartbeatTime = Clock::now();
                        outboundSession.active = true;
                        outboundSession.frames = outFrames;
                        outboundSession.peerChannelKnown = true;
                        outboundSession.peerChannel = outPeerChannel;
                        outboundSession.sockFd = outSockFd;
                        if (outSavedReconnect) {
                            if (peerState.confirmed)
                                savedPeerReconnectEnabled = false;
                            out << "outbound saved-peer heartbeat echoed; "
                                << outboundSession.readiness.describe(outboundSession.active, peerState)
                                << "; keeping session open\n";
                            flushPendingSwitchIfReady();
                        } else if (outPairingSettingsComplete) {
                            out << "outbound pairing heartbeat echoed; "
                                << outboundSession.readiness.describe(outboundSession.active, peerState)
                                << "; returning to main loop\n";
                            outReturnToMainLoop = true;
                        }
                    } else {
                        err << "outbound HeartbeatPacket echo failed: " << error << "\n";
                    }
                }
            }
        }
    }

    hidSwitcher.cancelPendingSwitches();
    (void)sessionWriter.flush();
    out << "outbound finished frames=" << outFrames << " connected=" << (outConnected ? 1 : 0) << "\n";
    outboundSession.lastHandoffCompleted =
        outboundSession.readiness.outboundHandoffCompleted(peerState, outboundSession.unpairRequested);
    outboundSession.lastPaired = SessionReadiness::paired(peerState) && !outSawRemoveFromFlow &&
                                 !outboundSession.unpairRequested;
    if (outPairingAfterRemove)
        postRemovePairingSessionActive = false;
    if (outSavedReconnect && !outSawRemoveFromFlow && !outboundSession.unpairRequested) {
        reconnectEnabled = !noReconnect;
        savedPeerPresenceEnabled = true;
        savedPeerReconnectEnabled = !noReconnect;
        out << "outbound saved-peer reconnect finished; restored discovery-triggered reconnect\n";
    }
    outboundSession.clear();
    return outFrames;
}

}  // namespace logi::flow::cli
