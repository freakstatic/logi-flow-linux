// SPDX-License-Identifier: GPL-2.0-or-later

#include "logi/flow/lib/session/FlowSessionInternal.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>

namespace logi::flow::session {

bool FlowSession::Impl::begin(SessionTime now) {
    if (started || !sink)
        return false;
    auto context = wire::ProtocolContext::create(config.identity);
    if (!context || config.bootstrapId.size() != 32 || config.bootstrapKey.size() != 32 ||
        config.localHostName.empty() || config.localHostName.size() > 64 ||
        config.localHostName.find_first_of("\r\n\0", 0, 3) != std::string::npos ||
        config.handshakeTimeout.count() <= 0 || config.partialFrameTimeout.count() <= 0 ||
        config.heartbeatInterval.count() <= 0 || config.switchRetryInterval.count() <= 0)
        return false;
    codec = std::move(context.value());
    if (!config.localSettingsBody.empty()) {
        if (decodedSettingsBody(config.localSettingsBody))
            localSettingsBody = config.localSettingsBody;
        else
            log("ignored invalid retained device Settings", true);
    }
    started = true;
    state.connected = true;
    time = now;
    timers.startedAt = timers.lastHeartbeatAt = now.monotonic;
    owner.beginSession();
    if (inbound())
        return true;
    std::string error;
    handshake.clientHello = wire::makePeerClientHelloMaterial(config.localHostName, &error);
    if (handshake.clientHello->clientHelloBody.empty() ||
        !wire::extractClientHandshakeMaterial(handshake.clientHello->clientHelloBody, nullptr, nullptr,
                                              &handshake.clientObject, &error)) {
        log("outbound ClientHello preparation failed: " + error, true);
        stop();
        return false;
    }
    const auto frame = wire::makeClientHelloFrame(handshake.clientHello->clientHelloBody, config.bootstrapId,
                                                  config.bootstrapKey, &error);
    if (!send(frame, SendFrame::Kind::Bootstrap))
        return false;
    log("sent ClientHello outbound");
    return true;
}

void FlowSession::Impl::bootstrap(const wire::PlaintextFarsPacket& packet) {
    std::string error;
    if (inbound()) {
        if (packet.klass() != "ClientHelloPacket")
            return;
        if (handshake.serverHello.empty()) {
            auto material = wire::makePeerServerHelloMaterial(packet.body, config.localHostName, &error);
            if (material.serverHelloBody.empty()) {
                log("failed to build ServerHello: " + error, true);
                stop();
                return;
            }
            keyId = std::move(material.sessionKeyId);
            key = std::move(material.sessionKey);
            handshake.serverHello = std::move(material.serverHelloBody);
            state.active = true;
        }
        if (send(wire::makeServerHelloFrame(handshake.serverHello, config.bootstrapId, config.bootstrapKey, &error),
                 SendFrame::Kind::Bootstrap))
            log("sent ServerHello");
        return;
    }
    if (packet.klass() != "ServerHelloPacket" || !keyId.empty())
        return;
    Bytes publicKey;
    Bytes serverObject;
    Bytes serverId;
    if (!wire::extractClientHandshakeMaterial(packet.body, &publicKey, &serverId, &serverObject, &error)) {
        log("outbound: failed to extract ServerHello: " + error, true);
        stop();
        return;
    }
    core::SecureBytes secret =
        wire::deriveX25519SharedSecret(handshake.clientHello->privateKey.asBytes(), publicKey, &error);
    if (secret.size() != 32) {
        stop();
        return;
    }
    const Bytes salt = Bytes(1, '\x01') + handshake.clientObject + serverObject;
    key = wire::deriveFromSecretAndSalt(secret.asBytes(), salt, 32, 1, "SHA512", &error);
    if (key.size() != 32) {
        stop();
        return;
    }
    keyId = std::move(serverId);
    handshake.clientHello.reset();
    handshake.clientObject.clear();
    state.active = true;
    // Preserve the native initiator sequence; there is no ClientKeyExchange.
    if (send(wire::makePromoteConnectionFrame(config.localHostName, config.bootstrapId, config.bootstrapKey, &error),
             SendFrame::Kind::Bootstrap, SendFailurePolicy::KeepSession))
        log("sent PromoteConnection outbound");
    auto body = codec->deviceConnectBody(false, config.localHostName, slot());
    if (body && send(device(body.value(), wire::DevicePacketProfile::Connect), SendFrame::Kind::Connect,
                     SendFailurePolicy::KeepSession))
        log("sent outbound DeviceData(ClientDeviceConnect)");
}

void FlowSession::Impl::connectedDevice(const Bytes& payload, bool serverConnect) {
    const auto info = codec->deviceConnect(payload);
    if (!info)
        log("DeviceConnect rejected: " + info.error().message(), true);
    if (info && serverConnect && config.mode == SessionMode::FreshPairing && negotiation.initialSettingsSent &&
        state.peerChannelKnown && info.value().hostName == state.peerHostName &&
        info.value().channel == state.peerChannel)
        return;
    if (info) {
        state.peerHostName = info.value().hostName;
        state.peerChannel = info.value().channel;
        state.peerChannelKnown = true;
        auto updated = state.peer;
        updated.valid = !config.remoteAddress.empty();
        updated.peerAddress = config.remoteAddress;
        updated.peerHostName = state.peerHostName;
        updated.localHostName = config.localHostName;
        updated.localChannel = config.localChannel;
        updated.peerChannel = state.peerChannel;
        updated.confirmed = inbound() ? state.peer.valid && state.peer.peerAddress == config.remoteAddress &&
                                            state.peer.peerChannel == state.peerChannel && state.peer.confirmed
                                      : saved() && state.peer.confirmed;
        if (inbound()) {
            negotiation.pendingPeer = updated;
            if (persist(updated))
                event(SessionEvent::Kind::PeerUpdated);
        } else if (saved()) {
            if (persist(updated))
                event(SessionEvent::Kind::PeerUpdated);
        } else {
            negotiation.pendingPeer = updated;
            state.peer = updated;  // Provisional endpoint exists even if its save fails.
            static_cast<void>(persist(updated));
            event(SessionEvent::Kind::PeerUpdated);
        }
        emit(DeviceConnected{.hostName = state.peerHostName, .channel = state.peerChannel});
    }
    if (info && serverConnect && config.mode == SessionMode::FreshPairing && !negotiation.initialSettingsSent) {
        // Native OnDevicePeerHandshakeCompleted submits current Settings
        // (0x1413fe480 -> SetSettings(true, local-source sentinel)). The
        // default local state has only our own row, revision zero. Announce
        // the current value; do not invent a peer row or increment for send.
        state.readiness.requireConfirmedHandoff();
        const auto body = initialSettingsBody();
        if (!body) {
            log(body.error().message(), true);
            stop();
            return;
        }
        if (!send(device(body.value(), wire::DevicePacketProfile::Settings, config.keyboardLinkTail),
                  SendFrame::Kind::Settings))
            return;
        negotiation.initialSettingsSent = true;
        if (const auto announced = decodedSettingsBody(body.value()))
            log("sent initial local Settings after ServerDeviceConnect counter=" + std::to_string(announced->counter));
        // Not a reply, remote acknowledgement, successful pairing or host
        // handoff. Leave reply budgets and no-Settings recovery untouched.
    }
    if (inbound() && !handshake.serverConnectSent) {
        auto body = codec->deviceConnectBody(true, config.localHostName, slot());
        if (body && send(device(body.value(), wire::DevicePacketProfile::Connect), SendFrame::Kind::Connect)) {
            handshake.serverConnectSent = true;
            log("sent DeviceData(ServerDeviceConnect) x1 channel=" + std::to_string(slot()));
        }
    } else if (info && postRemove() && !negotiation.postRemoveSettingsSent) {
        const auto counter = state.peer.settingsCounter == std::numeric_limits<std::uint32_t>::max()
                                 ? std::numeric_limits<std::uint32_t>::max()
                                 : (state.peer.settingsCounter > 0 ? state.peer.settingsCounter + 1 : 1);
        SettingsReplyParameters reply{
            .localChannel = wire::FlowChannelId(config.localChannel),
            .localKeyboardChannel = wire::KeyboardChannelId(config.localKeyboardChannel),
            .peerChannel = wire::FlowChannelId(state.peerChannel),
            .peerKeyboardChannel = wire::KeyboardChannelId(state.peerChannel),
            .counter = wire::SettingsCounterValue(counter),
        };
        if (send(settingsFrame({}, reply, {}), SendFrame::Kind::Settings, SendFailurePolicy::KeepSession)) {
            negotiation.postRemoveSettingsSent = true;
            state.lastSettingsCounter = counter;
            state.peer.settingsCounter = counter;
            if (state.peer.valid)
                static_cast<void>(persist(state.peer));
            log("sent outbound post-remove DeviceData(SettingsPacket) counter=" + std::to_string(counter));
            if (!negotiation.postRemoveFlowSent) {
                const auto body = wire::makeInitiateFlowBody(1, wire::kFlowEdgePositionForward);
                negotiation.postRemoveFlowSent = send(device(body, wire::DevicePacketProfile::InitiateForward),
                                                      SendFrame::Kind::InitiateFlow, SendFailurePolicy::KeepSession);
            }
        }
    }
}

bool FlowSession::Impl::initiate(const SwitchRequest& request) {
    const auto profile = request.direction == 0 ? wire::DevicePacketProfile::InitiateReverse
                                                : wire::DevicePacketProfile::InitiateForward;
    return send(device(wire::makeInitiateFlowBody(request.direction, request.position), profile),
                SendFrame::Kind::InitiateFlow, SendFailurePolicy::KeepSession);
}

bool FlowSession::Impl::sendSwitch(const SwitchRequest& request) {
    cancelSwitch();
    switching.tag = request.tag;
    for (int i = 0; i < request.count; ++i) {
        if (!initiate(request))
            return false;
        if (i == 0 && !request.suppressOptimisticSwitch && state.peerChannelKnown)
            emit(SwitchDevice{
                .channel = state.peerChannel,
                .toPeer = true,
                .source = SwitchDevice::Source::Optimistic,
                .requestTag = switching.tag,
            });
        if (request.adaptiveRetry)
            break;
    }
    state.localSwitchPending = true;
    if (request.adaptiveRetry) {
        switching.retryRequest = request;
        switching.retryAt = time.monotonic + config.switchRetryInterval;
    }
    return true;
}

void FlowSession::Impl::flushSwitch() {
    if (!switching.queuedRequest || (!inbound() && !state.readiness.ownerHandshakeObserved()) ||
        (switching.queuedRequest->notBefore && time.monotonic < *switching.queuedRequest->notBefore))
        return;
    const auto request = *switching.queuedRequest;
    static_cast<void>(sendSwitch(request));
}

void FlowSession::Impl::switchPacket(const wire::FarsPacket& packet) {
    if (packet.klass == "InitiateFlowPacket") {
        if (!enabled || !state.peer.enabled || packet.payload.size() != 8)
            return;
        const auto direction = wire::readU32BeAt(packet.payload, 0);
        const auto position = std::bit_cast<float>(wire::readU32BeAt(packet.payload, 4));
        if (std::isfinite(position)) {
            const auto move = PeerFlowMove{direction, std::clamp(position, 0.0F, 1.0F)};
            if (config.coordinatedPeers) {
                if (direction > 1 || !state.readiness.ready() || !sink(SessionAction(move)))
                    return;
            } else {
                emit(move);
            }
        } else if (config.coordinatedPeers) {
            return;
        }
        cancelSwitch();
        emit(PeerSwitchSignal{true});
        emit(CancelDeviceSwitches{});
        const bool acknowledged =
            send(device(wire::makeSetCurrentHostBody(slot()), wire::DevicePacketProfile::SetCurrentHost),
                 SendFrame::Kind::SetCurrentHost, peerReplyFailurePolicy());
        if (!acknowledged && inbound())
            return;
        if (acknowledged)
            log("peer InitiateFlow: SetCurrentHost target=" + std::to_string(slot()));
        if (state.peerChannelKnown)
            emit(SwitchDevice{
                .channel = state.peerChannel,
                .toPeer = false,
                .source = SwitchDevice::Source::PeerInitiate,
            });
    } else {
        if (config.coordinatedPeers && (!state.localSwitchPending || packet.payload.size() < 4 ||
                                        wire::readU32BeAt(packet.payload, 0) != state.peerChannel))
            return;  // An unsolicited/misdirected ACK cannot choose another physical slot.
        const bool toPeer = state.localSwitchPending;
        const auto requestTag = toPeer ? switching.tag : std::uint64_t{0};
        cancelSwitch();
        emit(PeerSwitchSignal{false});
        if (packet.payload.size() >= 4) {
            const auto target = wire::readU32BeAt(packet.payload, 0);
            if (toPeer)
                emit(SwitchAcknowledged{target});
            emit(SwitchDevice{
                .channel = target,
                .toPeer = toPeer,
                .source = SwitchDevice::Source::Acknowledgement,
                .requestTag = requestTag,
            });
        }
    }
}

}  // namespace logi::flow::session
