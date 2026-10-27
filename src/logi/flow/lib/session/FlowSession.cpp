#include "logi/flow/lib/session/FlowSession.hpp"

#include "logi/flow/lib/protocol/GlobalDataReassembler.hpp"
#include "logi/flow/lib/protocol/PlaintextPacket.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <exception>
#include <utility>

namespace logi::flow::session {
namespace {
namespace wire = lib;
using core::Error;
using core::ErrorCode;
using core::Result;

enum class SendFailurePolicy {
    CloseSession,
    KeepSession
};
enum class CallRequirement {
    StartedSession,
    AnyState
};

SessionReadiness::Mode readinessMode(SessionMode mode) {
    if (mode == SessionMode::Inbound)
        return SessionReadiness::Mode::Inbound;
    return mode == SessionMode::SavedReconnect ? SessionReadiness::Mode::OutboundSaved
                                               : SessionReadiness::Mode::OutboundPairing;
}
OutboundSettingsMode settingsMode(SessionMode mode) {
    if (mode == SessionMode::SavedReconnect)
        return OutboundSettingsMode::SavedReconnect;
    return mode == SessionMode::PostRemovePairing ? OutboundSettingsMode::PostRemovePairing
                                                  : OutboundSettingsMode::FreshPairing;
}
}  // namespace

SessionTime SessionTime::now() {
    return {
        .monotonic = Clock::now(),
        .unixSeconds =
            std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
                .count(),
    };
}

struct FlowSession::Impl {
    struct HandshakeState {
        std::optional<wire::PeerClientHelloMaterial> clientHello;
        Bytes clientObject;
        Bytes serverHello;
        bool serverConnectSent = false;
    } handshake;

    struct SettingsState {
        bool pairingComplete = false;
        bool postRemoveSettingsSent = false;
        bool postRemoveFlowSent = false;
        bool postRemoveOwnerSent = false;
        Bytes lastPayload;
        std::optional<PeerState> pendingPeer;
    } negotiation;

    struct SwitchState {
        std::optional<SwitchRequest> queuedRequest;
        std::optional<SwitchRequest> retryRequest;
        std::optional<Clock::time_point> retryAt;
        std::uint64_t tag = 0;
    } switching;

    struct TimerState {
        Clock::time_point startedAt{};
        Clock::time_point lastHeartbeatAt{};
        std::optional<Clock::time_point> partialFrameSince;
        std::int64_t lastReceivedUnixSeconds = 0;
    } timers;

    SessionConfig config;
    SessionSink sink;
    std::optional<wire::ProtocolContext> codec;
    SessionSnapshot state;
    FlowOwnership owner;
    SessionTime time{};
    bool started = false;
    bool busy = false;
    bool enabled = true;
    Bytes input;
    Bytes keyId;
    core::SecureBytes key;

    Impl(SessionConfig value, SessionSink effects)
        : config(std::move(value)), sink(std::move(effects)), owner(config.initialOwnership) {
        state.peer = config.peer;
        state.peerHostName = config.peer.peerHostName;
        state.peerChannel = config.mode != SessionMode::Inbound && config.peer.valid ? config.peer.peerChannel : 0;
        state.readiness.reset(readinessMode(config.mode));
    }

    bool inbound() const { return config.mode == SessionMode::Inbound; }
    bool saved() const { return config.mode == SessionMode::SavedReconnect; }
    bool postRemove() const { return config.mode == SessionMode::PostRemovePairing; }
    std::uint32_t slot() const { return wire::flowSlotFromLocalChannel(config.localChannel); }
    SendFailurePolicy peerReplyFailurePolicy() const {
        return inbound() ? SendFailurePolicy::CloseSession : SendFailurePolicy::KeepSession;
    }
    template <class T>
    void emit(T action) {
        static_cast<void>(sink(SessionAction(std::move(action))));
    }
    void log(std::string message, bool error = false) {
        emit(Diagnostic{.error = error, .message = std::move(message)});
    }
    void event(SessionEvent::Kind kind) { emit(SessionEvent{kind}); }
    void refresh() { state.readiness.refresh(state.connected && state.active, state.peer, state.peerChannelKnown); }

    void cancelSwitch() {
        state.localSwitchPending = false;
        switching.retryRequest.reset();
        switching.retryAt.reset();
        switching.queuedRequest.reset();
    }
    void stop() {
        if (!state.connected)
            return;
        state.connected = false;
        state.active = false;
        cancelSwitch();
        refresh();
        emit(CancelDeviceSwitches{});
        event(SessionEvent::Kind::Closed);
    }
    bool send(const Bytes& bytes, SendFrame::Kind kind, SendFailurePolicy failure = SendFailurePolicy::CloseSession) {
        if (bytes.empty() || !sink(SessionAction(SendFrame{.bytes = bytes, .kind = kind}))) {
            log("Flow frame preparation/output failed", true);
            if (failure == SendFailurePolicy::CloseSession)
                stop();
            return false;
        }
        return true;
    }
    bool send(Result<Bytes> bytes, SendFrame::Kind kind, SendFailurePolicy failure = SendFailurePolicy::CloseSession) {
        if (!bytes) {
            log(bytes.error().message(), true);
            if (failure == SendFailurePolicy::CloseSession)
                stop();
            return false;
        }
        return send(bytes.value(), kind, failure);
    }
    bool persist(PeerState peer) {
        if (!sink(SessionAction(PersistPeer{peer}))) {
            log("failed to save peer state", true);
            return false;
        }
        state.peer = std::move(peer);
        return true;
    }
    Result<Bytes> device(const Bytes& body, wire::DevicePacketProfile profile, const Bytes& tail = {}) {
        return codec->deviceFrame(body, slot(), profile, config.bootstrapId, config.bootstrapKey, keyId, key, tail);
    }
    Result<Bytes> settingsFrame(const std::vector<wire::SettingsRow>& rows, const SettingsReplyParameters& reply,
                                const Bytes& receivedTail) {
        wire::SettingsPacket settings{
            .localHostName = config.localHostName,
            .localChannel = reply.localChannel.value(),
            .localKeyboardChannel = reply.localKeyboardChannel.value(),
            .peerHostName = state.peerHostName,
            .peerChannel = reply.peerChannel.value(),
            .peerKeyboardChannel = reply.peerKeyboardChannel.value(),
            .counter = reply.counter.value(),
            .peerEnabled = state.peer.enabled,
            .localEnabled = true,
            .templateRows = rows,
        };
        auto body = codec->settingsBody(settings);
        if (!body)
            return body.error();
        return device(body.value(), wire::DevicePacketProfile::Settings,
                      config.keyboardLinkTail.empty() ? receivedTail : config.keyboardLinkTail);
    }
    void completePhase() {
        state.phaseComplete = true;
        event(SessionEvent::Kind::PairingPhaseComplete);
    }
    bool confirmPending(std::uint32_t counter) {
        if (!negotiation.pendingPeer)
            return SessionReadiness::paired(state.peer);
        auto confirmed = *negotiation.pendingPeer;
        confirmed.confirmed = true;
        confirmed.settingsCounter = counter;
        if (!persist(confirmed))
            return false;
        negotiation.pendingPeer.reset();
        log(inbound() ? "saved finalized inbound peer" : "saved finalized outbound peer");
        return true;
    }

    bool begin(SessionTime now) {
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

    void bootstrap(const wire::PlaintextFarsPacket& packet) {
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
        core::SecureBytes secret = wire::deriveX25519SharedSecret(handshake.clientHello->privateKey, publicKey, &error);
        if (secret.size() != 32) {
            stop();
            return;
        }
        const Bytes salt = Bytes(1, '\x01') + handshake.clientObject + serverObject;
        key = wire::deriveFromSecretAndSalt(secret, salt, 32, 1, "SHA512", &error);
        if (key.size() != 32) {
            stop();
            return;
        }
        keyId = std::move(serverId);
        handshake.clientHello.reset();
        handshake.clientObject.clear();
        state.active = true;
        // Preserve the native initiator sequence; there is no ClientKeyExchange.
        if (send(
                wire::makePromoteConnectionFrame(config.localHostName, config.bootstrapId, config.bootstrapKey, &error),
                SendFrame::Kind::Bootstrap, SendFailurePolicy::KeepSession))
            log("sent PromoteConnection outbound");
        auto body = codec->deviceConnectBody(false, config.localHostName, slot());
        if (body && send(device(body.value(), wire::DevicePacketProfile::Connect), SendFrame::Kind::Connect,
                         SendFailurePolicy::KeepSession))
            log("sent outbound DeviceData(ClientDeviceConnect)");
    }

    void connectedDevice(const Bytes& payload) {
        const auto info = codec->deviceConnect(payload);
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
        if (inbound() && !handshake.serverConnectSent) {
            auto body = codec->deviceConnectBody(true, config.localHostName, slot());
            if (body && send(device(body.value(), wire::DevicePacketProfile::Connect), SendFrame::Kind::Connect)) {
                handshake.serverConnectSent = true;
                log("sent DeviceData(ServerDeviceConnect) x1 channel=" + std::to_string(slot()));
            }
        } else if (info && postRemove() && !negotiation.postRemoveSettingsSent) {
            const auto counter = state.peer.settingsCounter > 0 ? state.peer.settingsCounter + 1 : 1;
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
                    negotiation.postRemoveFlowSent =
                        send(device(body, wire::DevicePacketProfile::InitiateForward), SendFrame::Kind::InitiateFlow,
                             SendFailurePolicy::KeepSession);
                }
            }
        }
    }

    void keyboard(const wire::DecodedSettings& settings) {
        if (settings.keyboardIdentity && config.keyboardSerialIdentity.size() == 8 &&
            settings.keyboardIdentity->substr(4) == config.keyboardSerialIdentity.substr(4) &&
            codec->identity().keyboard != *settings.keyboardIdentity) {
            static_cast<void>(codec->setKeyboardIdentity(*settings.keyboardIdentity));
            emit(KeyboardIdentityLearned{*settings.keyboardIdentity});
        }
        const bool matches = settings.keyboardIdentity && *settings.keyboardIdentity == codec->identity().keyboard;
        for (const auto& row : settings.rows) {
            if (row.hostName == state.peerHostName && row.channel == state.peerChannel) {
                state.peerKeyboardChannel = row.keyboardChannel;
                emit(KeyboardMapping{matches ? row.keyboardChannel : wire::unsetSettingsKeyboardChannel()});
            }
        }
    }

    void removed() {
        const auto removedPeer = negotiation.pendingPeer.value_or(state.peer);
        negotiation.pendingPeer.reset();
        state.removed = true;
        state.readiness.remove();
        state.peer = {};
        state.peer.localHostName = config.localHostName;
        state.peer.localChannel = config.localChannel;
        emit(ForgetPeer{removedPeer});
        stop();
    }

    void receivedSettings(const Bytes& payload, const Bytes& devicePayload) {
        const auto decoded = codec->settings(payload);
        if (decoded)
            keyboard(decoded.value());
        if (!inbound() && payload == negotiation.lastPayload) {
            log("received duplicate outbound SettingsPacket; ignoring retransmit");
            return;
        }
        if (!inbound())
            negotiation.lastPayload = payload;
        state.lastSettingsCounter = codec->settingsCounter(payload).valueOr(state.lastSettingsCounter);
        const auto rows = decoded ? decoded.value().rows : std::vector<wire::SettingsRow>{};
        const SettingsPeerContext peer{
            .localHostName = config.localHostName,
            .localChannel = config.localChannel,
            .localKeyboardChannel = config.localKeyboardChannel,
            .peerHostName = state.peerHostName,
            .peerChannel = state.peerChannel,
        };
        const auto tail = wire::extractDeviceDataSettingsTail(devicePayload, config.bootstrapId);
        if (inbound()) {
            const auto plan = planInboundSettings(rows, peer, state.lastSettingsCounter, state.settingsReplies > 0,
                                                  !config.keyboardLinkTail.empty());
            if (plan.removeFromFlow) {
                removed();
                return;
            }
            state.peer.settingsCounter = state.lastSettingsCounter;
            if (state.peer.valid)
                static_cast<void>(persist(state.peer));
            if (plan.sendReply) {
                if (!send(settingsFrame(rows, plan.reply, tail), SendFrame::Kind::Settings))
                    return;
                ++state.settingsReplies;
                log("sent DeviceData(SettingsPacket) x1 counter=" + std::to_string(plan.reply.counter.value()));
            }
            if (plan.peerRowsConfirmed && confirmPending(state.lastSettingsCounter)) {
                state.readiness.finalizeSettings();
                event(SessionEvent::Kind::SettingsFinalized);
            }
            refresh();
            return;
        }
        if (state.peer.valid && state.lastSettingsCounter > state.peer.settingsCounter) {
            state.peer.settingsCounter = state.lastSettingsCounter;
            static_cast<void>(persist(state.peer));
        }
        const auto plan = planOutboundSettings(rows, peer, state.lastSettingsCounter, settingsMode(config.mode),
                                               state.peer.confirmed, static_cast<int>(state.settingsReplies));
        if (plan.action == OutboundSettingsPlan::Action::RemoveFromFlow) {
            removed();
            return;
        }
        if (plan.action == OutboundSettingsPlan::Action::SavedReconnect) {
            if (plan.sendReply && send(settingsFrame(rows, plan.reply, tail), SendFrame::Kind::Settings,
                                       SendFailurePolicy::KeepSession)) {
                ++state.settingsReplies;
                state.lastSettingsCounter = plan.reply.counter.value();
                if (state.peer.valid) {
                    auto updated = state.peer;
                    updated.settingsCounter = state.lastSettingsCounter;
                    if (plan.peerRowsConfirmed)
                        updated.confirmed = true;
                    static_cast<void>(persist(updated));
                }
                log("saved-peer reconnect: sent DeviceData(SettingsPacket) counter=" +
                    std::to_string(state.lastSettingsCounter));
            } else if (!plan.sendReply && plan.peerRowsConfirmed && !state.peer.confirmed) {
                auto confirmed = state.peer;
                confirmed.confirmed = true;
                static_cast<void>(persist(confirmed));
            }
            // Preserve the existing readiness transition: the next owner or
            // heartbeat refreshes it, not this saved Settings reply itself.
            return;
        }
        if (plan.action == OutboundSettingsPlan::Action::FinalizeWithoutReply) {
            if (!confirmPending(state.lastSettingsCounter))
                return;
            negotiation.pairingComplete = true;
            state.readiness.finalizeSettings();
            refresh();
            event(SessionEvent::Kind::SettingsFinalized);
            if (state.peer.valid) {
                state.peer.settingsCounter = state.lastSettingsCounter;
                static_cast<void>(persist(state.peer));
            }
            completePhase();
        } else if (plan.action == OutboundSettingsPlan::Action::Reply) {
            if (!send(settingsFrame(rows, plan.reply, tail), SendFrame::Kind::Settings, SendFailurePolicy::KeepSession))
                return;
            ++state.settingsReplies;
            state.lastSettingsCounter = plan.reply.counter.value();
            if (state.peer.valid) {
                state.peer.settingsCounter = state.lastSettingsCounter;
                static_cast<void>(persist(state.peer));
            }
            state.readiness.awaitOwnerHandshake();
            negotiation.pairingComplete = true;
            if (plan.peerRowsConfirmed && confirmPending(state.lastSettingsCounter))
                state.readiness.finalizeSettings();
            refresh();
            event(SessionEvent::Kind::PairingReplied);
            completePhase();
        }
    }

    bool initiate(const SwitchRequest& request) {
        const auto profile = request.direction == 0 ? wire::DevicePacketProfile::InitiateReverse
                                                    : wire::DevicePacketProfile::InitiateForward;
        return send(device(wire::makeInitiateFlowBody(request.direction, request.position), profile),
                    SendFrame::Kind::InitiateFlow, SendFailurePolicy::KeepSession);
    }
    bool sendSwitch(const SwitchRequest& request) {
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
    void flushSwitch() {
        if (!switching.queuedRequest || (!inbound() && !state.readiness.ownerHandshakeObserved()) ||
            (switching.queuedRequest->notBefore && time.monotonic < *switching.queuedRequest->notBefore))
            return;
        const auto request = *switching.queuedRequest;
        static_cast<void>(sendSwitch(request));
    }
    void switchPacket(const wire::FarsPacket& packet) {
        if (packet.klass == "InitiateFlowPacket") {
            if (!enabled || !state.peer.enabled || packet.payload.size() != 8)
                return;
            const auto position = std::bit_cast<float>(wire::readU32BeAt(packet.payload, 4));
            if (std::isfinite(position))
                emit(PeerFlowMove{
                    .direction = wire::readU32BeAt(packet.payload, 0),
                    .position = std::clamp(position, 0.0F, 1.0F),
                });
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
            const bool toPeer = state.localSwitchPending;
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
                    .requestTag = switching.tag,
                });
            }
        }
    }

    void ownerPacket(const Bytes& payload) {
        const auto parsed = wire::parseSetOwnerPayloadResult(payload);
        if (!parsed)
            return;
        owner.observeRemote(parsed.value());
        log("received SetOwner previous=" + parsed.value().previousHostName +
            " previousOs=" + std::to_string(parsed.value().previousOs) + " current=" + parsed.value().currentHostName +
            " currentOs=" + std::to_string(parsed.value().currentOs));
        state.readiness.noteOwnerHandshake();
        refresh();
        event(SessionEvent::Kind::OwnerHandshake);
        if (saved())
            flushSwitch();
        else if (!inbound() && negotiation.pairingComplete)
            completePhase();
    }
    void heartbeat(const Bytes& body) {
        if (!send(wire::makeHeartbeatEchoFrame(body, keyId, key), SendFrame::Kind::Heartbeat, peerReplyFailurePolicy()))
            return;
        log(inbound() ? "echoed HeartbeatPacket" : "echoed outbound HeartbeatPacket");
        if (inbound())
            return;
        if (postRemove() && negotiation.postRemoveSettingsSent && !negotiation.pairingComplete &&
            !negotiation.postRemoveOwnerSent &&
            send(wire::makeGlobalSetOwnerFrame(config.localHostName, keyId, key), SendFrame::Kind::Owner,
                 SendFailurePolicy::KeepSession)) {
            negotiation.postRemoveOwnerSent = true;
            negotiation.pairingComplete = true;
        }
        state.readiness.noteHeartbeatEchoed();
        state.peerChannelKnown = true;
        refresh();
        timers.lastHeartbeatAt = time.monotonic;
        event(SessionEvent::Kind::OwnerHandshake);
        if (saved())
            flushSwitch();
        else if (negotiation.pairingComplete)
            completePhase();
    }

    wire::GlobalDataReassembler globals;
    void packet(const wire::PlaintextFarsPacket& parsed) {
        const auto& klass = parsed.klass();
        if (klass == "DeviceDataPacket") {
            const auto inner = codec->devicePacket(parsed.payload(), config.bootstrapId, config.bootstrapKey);
            if (!inner)
                return;
            if (inner.value().klass == "ClientDeviceConnectPacket" ||
                (!inbound() && inner.value().klass == "ServerDeviceConnectPacket"))
                connectedDevice(inner.value().payload);
            else if (inner.value().klass == "SettingsPacket")
                receivedSettings(inner.value().payload, parsed.payload());
            else if (inner.value().klass == "InitiateFlowPacket" || inner.value().klass == "SetCurrentHostPacket")
                switchPacket(inner.value());
            else if (wire::isClipboardPacket(inner.value().klass))
                emit(ClipboardPacket{inner.value()});
        } else if (klass == "GlobalDataPacket") {
            auto result = globals.accept(parsed.payload(), time.monotonic);
            if (!result) {
                log("GlobalData rejected: " + result.error().message(), true);
                return;
            }
            if (!result.value())
                return;
            const auto& inner = result.value()->inner;
            if (inner.klass == "SetOwnerPacket")
                ownerPacket(inner.payload);
            else if (wire::isClipboardPacket(inner.klass))
                emit(ClipboardPacket{inner});
        } else if (klass == "HeartbeatPacket") {
            heartbeat(parsed.body);
        }
    }
    void frame(const Bytes& raw) {
        wire::Frame decoded;
        Bytes plaintext;
        if (!wire::parseMarconiFrame(raw, &decoded))
            return;
        const bool boot = decoded.keyId == config.bootstrapId;
        if (!boot && (keyId.empty() || decoded.keyId != keyId))
            return;
        if (!wire::decryptAesGcm(decoded, boot ? config.bootstrapKey : static_cast<const Bytes&>(key), &plaintext))
            return;
        auto parsed = wire::parsePlaintextFarsPacket(plaintext);
        if (parsed.parsed())
            timers.lastReceivedUnixSeconds = time.unixSeconds;
        if (boot)
            bootstrap(parsed);
        else {
            ++state.frames;
            packet(parsed);
        }
    }

    void publishOwner() {
        const bool eligible = inbound()
                                  ? state.readiness.settingsFinalized()
                                  : SessionReadiness::paired(state.peer) &&
                                        (saved() ? state.settingsReplies > 0 : state.readiness.settingsFinalized());
        if (!enabled || !state.peer.enabled || !eligible || !owner.pendingLocalClaim() || keyId.empty())
            return;
        const auto claim = owner.localClaim(config.localHostName);
        if (send(wire::makeGlobalSetOwnerFrame(config.localHostName, claim, keyId, key), SendFrame::Kind::Owner)) {
            owner.commitLocalClaim(config.localHostName);
            log("sent SetOwner local mouse previous=" + claim.previousHostName +
                " previousOs=" + std::to_string(claim.previousOs) + " current=" + claim.currentHostName +
                " currentOs=" + std::to_string(claim.currentOs));
            if (inbound()) {
                state.readiness.noteOwnerHandshake();
                refresh();
            }
        }
    }
    bool tick(SessionTime now, TickMode mode) {
        time = now;
        const bool idle = mode == TickMode::TransportIdle;
        if ((!state.peerChannelKnown && time.monotonic - timers.startedAt >= config.handshakeTimeout) ||
            (timers.partialFrameSince && time.monotonic - *timers.partialFrameSince >= config.partialFrameTimeout)) {
            log("Flow handshake/partial frame timed out", true);
            stop();
            return false;
        }
        publishOwner();
        if (!enabled || !state.peer.enabled)
            cancelSwitch();
        else
            flushSwitch();
        if (idle && state.connected && switching.retryRequest && switching.retryAt &&
            time.monotonic >= *switching.retryAt && state.localSwitchPending) {
            const auto request = *switching.retryRequest;
            switching.retryRequest.reset();
            switching.retryAt.reset();
            static_cast<void>(initiate(request));
        }
        if (idle && inbound() && !keyId.empty() &&
            time.monotonic - timers.lastHeartbeatAt >= config.heartbeatInterval) {
            static_cast<void>(
                send(wire::makeHeartbeatFrame(timers.lastReceivedUnixSeconds, time.unixSeconds, keyId, key),
                     SendFrame::Kind::Heartbeat, SendFailurePolicy::KeepSession));
            timers.lastHeartbeatAt = time.monotonic;
        }
        return state.connected;
    }

    template <class T = bool, class F>
    Result<T> call(F function, CallRequirement requirement = CallRequirement::StartedSession) {
        if (busy)
            return Error(ErrorCode::InvalidArgument, "FlowSession cannot be re-entered from its sink");
        if (requirement == CallRequirement::StartedSession && (!started || !state.connected))
            return Error(ErrorCode::NotConnected, "FlowSession is not connected");
        struct Guard {
            bool& value;
            ~Guard() { value = false; }
        } guard{busy};
        busy = true;
        try {
            return function();
        } catch (const std::exception& error) {
            state.connected = false;
            state.active = false;
            cancelSwitch();
            refresh();
            return Error(ErrorCode::Internal, error.what());
        } catch (...) {
            state.connected = false;
            state.active = false;
            cancelSwitch();
            refresh();
            return Error(ErrorCode::Internal, "FlowSession sink/codec failed");
        }
    }
};

FlowSession::FlowSession(SessionConfig config, SessionSink sink)
    : impl_(std::make_unique<Impl>(std::move(config), std::move(sink))) {
}
FlowSession::~FlowSession() = default;
FlowSession::FlowSession(FlowSession&&) noexcept = default;
FlowSession& FlowSession::operator=(FlowSession&&) noexcept = default;

Result<bool> FlowSession::start(SessionTime time) {
    return impl_->call(
        [&]() -> Result<bool> {
            if (!impl_->begin(time))
                return Error(ErrorCode::InvalidArgument, "invalid session configuration or failed initial write");
            return true;
        },
        CallRequirement::AnyState);
}
Result<bool> FlowSession::receive(ByteView bytes, SessionTime time) {
    return impl_->call([&]() -> Result<bool> {
        impl_->time = time;
        constexpr auto limit = wire::kMaxMarconiFrameBytes + std::size_t{8192};
        if (bytes.size() > limit - impl_->input.size()) {
            impl_->stop();
            return Error(ErrorCode::OutOfRange, "Flow input buffer limit exceeded");
        }
        if (!bytes.empty() && !impl_->timers.partialFrameSince)
            impl_->timers.partialFrameSince = time.monotonic;
        impl_->input.append(bytes);
        Bytes frame;
        while (impl_->state.connected) {
            const auto status = wire::readOneFrame(&impl_->input, &frame);
            if (status == wire::FrameReadStatus::Incomplete)
                break;
            if (status == wire::FrameReadStatus::Invalid) {
                impl_->stop();
                return Error(ErrorCode::Protocol, "invalid or oversized Flow frame");
            }
            impl_->timers.partialFrameSince = impl_->input.empty() ? std::nullopt : std::optional(time.monotonic);
            impl_->frame(frame);
        }
        return impl_->state.connected;
    });
}
Result<bool> FlowSession::tick(SessionTime time, TickMode mode) {
    return impl_->call([&] { return impl_->tick(time, mode); });
}
Result<bool> FlowSession::tick(SessionTime time, bool idle) {
    return tick(time, idle ? TickMode::TransportIdle : TickMode::TransportBusy);
}
Result<bool> FlowSession::requestSwitch(SwitchRequest request, SessionTime time) {
    return impl_->call([&]() -> Result<bool> {
        if (!impl_->enabled || !impl_->state.peer.enabled || impl_->keyId.empty())
            return Error(ErrorCode::NotConnected, "Flow switching is disabled or keys are unavailable");
        if (request.direction > 1 || !std::isfinite(request.position) || request.position < 0 || request.position > 1 ||
            request.count < 1 || request.count > 10)
            return Error(ErrorCode::InvalidArgument, "invalid Flow switch position/count");
        impl_->time = time;
        if ((!impl_->inbound() && !impl_->state.readiness.ownerHandshakeObserved()) ||
            (request.notBefore && time.monotonic < *request.notBefore)) {
            impl_->switching.queuedRequest = request;
            return true;
        }
        return impl_->sendSwitch(request);
    });
}
Result<PeerSettingsOutcome> FlowSession::updatePeerSettings(bool enabled, std::optional<std::uint32_t> counter) {
    return impl_->call<PeerSettingsOutcome>([&]() -> Result<PeerSettingsOutcome> {
        if (!impl_->state.peerChannelKnown || impl_->keyId.empty())
            return Error(ErrorCode::NotConnected, "Flow peer channel/keys unavailable");
        SettingsReplyParameters reply{
            .localChannel = wire::FlowChannelId(impl_->config.localChannel),
            .localKeyboardChannel = wire::KeyboardChannelId(impl_->config.localKeyboardChannel),
            .peerChannel = wire::FlowChannelId(impl_->state.peerChannel),
            .peerKeyboardChannel = wire::KeyboardChannelId(impl_->state.peerKeyboardChannel),
            .counter = wire::SettingsCounterValue(counter.value_or(impl_->state.lastSettingsCounter + 1)),
        };
        const bool previous = impl_->state.peer.enabled;
        impl_->state.peer.enabled = enabled;
        if (!impl_->send(impl_->settingsFrame({}, reply, {}), SendFrame::Kind::Settings,
                         SendFailurePolicy::KeepSession)) {
            impl_->state.peer.enabled = previous;
            return Error(ErrorCode::Io, "failed to send peer Settings");
        }
        impl_->state.lastSettingsCounter = reply.counter.value();
        impl_->state.peer.settingsCounter = reply.counter.value();
        return impl_->persist(impl_->state.peer) ? PeerSettingsOutcome::Applied
                                                 : PeerSettingsOutcome::AppliedButNotPersisted;
    });
}
Result<bool> FlowSession::setPeerEnabled(bool enabled, std::optional<std::uint32_t> counter) {
    return updatePeerSettings(enabled, counter).transform([](PeerSettingsOutcome outcome) {
        return outcome == PeerSettingsOutcome::Applied;
    });
}
Result<bool> FlowSession::refreshSettings() {
    return impl_->call([&]() -> Result<bool> {
        if (!impl_->state.peerChannelKnown || impl_->keyId.empty())
            return Error(ErrorCode::NotConnected, "Flow peer channel/keys unavailable");
        SettingsReplyParameters reply{
            .localChannel = wire::FlowChannelId(impl_->config.localChannel),
            .localKeyboardChannel = wire::KeyboardChannelId(impl_->config.localKeyboardChannel),
            .peerChannel = wire::FlowChannelId(impl_->state.peerChannel),
            .peerKeyboardChannel = wire::KeyboardChannelId(impl_->state.peerKeyboardChannel),
            .counter = wire::SettingsCounterValue(impl_->state.lastSettingsCounter + 1),
        };
        if (!impl_->send(impl_->settingsFrame({}, reply, {}), SendFrame::Kind::Settings,
                         SendFailurePolicy::KeepSession))
            return Error(ErrorCode::Io, "failed to refresh peer Settings");
        impl_->state.lastSettingsCounter = reply.counter.value();
        return true;
    });
}
Result<bool> FlowSession::removePeer() {
    return impl_->call([&]() -> Result<bool> {
        impl_->refresh();
        if (!impl_->state.readiness.ready())
            return Error(ErrorCode::NotConnected, "Flow peer is not ready for removal");
        auto body = impl_->codec->removalBody(impl_->config.localChannel, impl_->state.peerChannel,
                                              impl_->state.lastSettingsCounter + 1);
        if (!body)
            return body.error();
        if (!impl_->send(
                impl_->device(body.value(), wire::DevicePacketProfile::Settings, impl_->config.keyboardLinkTail),
                SendFrame::Kind::Removal))
            return false;
        impl_->removed();
        return true;
    });
}
Result<bool> FlowSession::sendClipboard(const Bytes& body) {
    return impl_->call([&] {
        auto frames = wire::makeGlobalDataFrames(impl_->config.localHostName, body, impl_->keyId, impl_->key);
        if (frames.empty())
            return false;
        Bytes bundle;
        for (const auto& frame : frames)
            bundle += frame;
        return impl_->send(bundle, SendFrame::Kind::Clipboard);
    });
}
void FlowSession::close() {
    if (impl_->busy)
        return;
    static_cast<void>(impl_->call(
        [&] {
            impl_->stop();
            return true;
        },
        CallRequirement::AnyState));
    impl_->cancelSwitch();
    impl_->key.clear();
    impl_->keyId.clear();
    impl_->handshake.clientHello.reset();
    impl_->handshake.clientObject.clear();
    impl_->handshake.serverHello.clear();
    impl_->input.clear();
    impl_->globals.reset();
    impl_->timers.partialFrameSince.reset();
}
void FlowSession::setEnabled(bool enabled) {
    if (impl_->busy)
        return;
    impl_->enabled = enabled;
    if (!enabled)
        impl_->cancelSwitch();
}
void FlowSession::observeMouse(std::optional<int> hostIndex) {
    if (!impl_->busy)
        impl_->owner.observeMouse(hostIndex, impl_->slot());
}
void FlowSession::updateHostState(HostStateUpdate update) {
    if (impl_->busy)
        return;
    impl_->state.peer = std::move(update.peer);
    impl_->config.localKeyboardChannel = update.localKeyboardChannel;
    impl_->config.keyboardLinkTail = std::move(update.keyboardLinkTail);
    impl_->config.keyboardSerialIdentity = std::move(update.keyboardSerialIdentity);
    if (update.lastSettingsCounter)
        impl_->state.lastSettingsCounter = *update.lastSettingsCounter;
    if (impl_->codec)
        static_cast<void>(impl_->codec->setKeyboardIdentity(std::move(update.keyboardIdentity)));
}
void FlowSession::updateHostState(const PeerState& peer, std::uint32_t keyboardChannel, Bytes tail, Bytes identity,
                                  Bytes serialIdentity, std::optional<std::uint32_t> counter) {
    updateHostState({
        .peer = peer,
        .localKeyboardChannel = keyboardChannel,
        .keyboardLinkTail = std::move(tail),
        .keyboardIdentity = std::move(identity),
        .keyboardSerialIdentity = std::move(serialIdentity),
        .lastSettingsCounter = counter,
    });
}
std::optional<Clock::time_point> FlowSession::nextDeadline() const {
    if (!impl_->state.connected)
        return std::nullopt;
    auto deadline = impl_->switching.retryAt;
    auto include = [&](Clock::time_point value) {
        if (!deadline || value < *deadline)
            deadline = value;
    };
    if (!impl_->state.peerChannelKnown)
        include(impl_->timers.startedAt + impl_->config.handshakeTimeout);
    if (impl_->timers.partialFrameSince)
        include(*impl_->timers.partialFrameSince + impl_->config.partialFrameTimeout);
    if (impl_->inbound() && !impl_->keyId.empty())
        include(impl_->timers.lastHeartbeatAt + impl_->config.heartbeatInterval);
    if ((impl_->inbound() || impl_->state.readiness.ownerHandshakeObserved()) && impl_->switching.queuedRequest &&
        impl_->switching.queuedRequest->notBefore)
        include(*impl_->switching.queuedRequest->notBefore);
    return deadline;
}
const SessionSnapshot& FlowSession::snapshot() const {
    return impl_->state;
}
const FlowOwnership& FlowSession::ownership() const {
    return impl_->owner;
}
FlowOwnership& FlowSession::ownership() {
    return impl_->owner;
}
const wire::ProtocolIdentity& FlowSession::identity() const {
    return impl_->codec ? impl_->codec->identity() : impl_->config.identity;
}
const Bytes& FlowSession::sessionKeyId() const {
    return impl_->keyId;
}
const Bytes& FlowSession::sessionKey() const {
    return impl_->key;
}

}  // namespace logi::flow::session
