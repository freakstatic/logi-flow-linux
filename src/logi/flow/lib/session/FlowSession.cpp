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
        bool initialSettingsSent = false;
        bool localRowReplied = false;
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
        std::optional<Clock::time_point> lastSessionFrameAt;
        std::optional<Clock::time_point> savedSettingsRepliedAt;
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
    Bytes localSettingsBody;
    std::optional<wire::DecodedSettings> receivedSettingsSnapshot;
    Bytes preparedSettingsBody;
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
            preparedSettingsBody.clear();
            log("Flow frame preparation/output failed", true);
            if (failure == SendFailurePolicy::CloseSession)
                stop();
            return false;
        }
        if (kind == SendFrame::Kind::Settings || kind == SendFrame::Kind::Removal) {
            auto body = std::exchange(preparedSettingsBody, {});
            if (!body.empty())
                rememberSettings(body, kind == SendFrame::Kind::Removal);
        }
        return true;
    }
    bool send(Result<Bytes> bytes, SendFrame::Kind kind, SendFailurePolicy failure = SendFailurePolicy::CloseSession) {
        if (!bytes) {
            preparedSettingsBody.clear();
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
        preparedSettingsBody.clear();
        auto frame = codec->deviceFrame(body, slot(), profile, config.bootstrapId, config.bootstrapKey, keyId, key, tail);
        if (frame && profile == wire::DevicePacketProfile::Settings && decodedSettingsBody(body))
            preparedSettingsBody = body;
        return frame;
    }

    std::optional<wire::DecodedSettings> decodedSettingsBody(const Bytes& body) const {
        if (body.size() > 4096)
            return std::nullopt;
        const auto packet = wire::parseFarsPacketResult(body);
        if (!packet || packet.value().klass != "SettingsPacket" ||
            wire::makeFarsPacket("SettingsPacket", 1, packet.value().payload) != body)
            return std::nullopt;
        const auto value = codec->settings(packet.value().payload);
        return value ? std::optional(value.value()) : std::nullopt;
    }

    void rememberSettings(const Bytes& body, bool removal = false) {
        const auto value = decodedSettingsBody(body);
        if (!value)
            return;
        auto retained = body;
        if (removal) {
            // Native removal clears the peer topology, then restores its own
            // hostname before saving the per-device Settings (SetSettings's
            // final local-host insertion). Keep revision/preferences, not peers.
            auto preferences = value->preferences;
            preferences.keyboardLink = false;
            wire::SettingsPacket local{
                .localHostName = config.localHostName,
                .localChannel = config.localChannel,
                .peerHostName = {},
                .counter = value->counter,
                .templateRows = {},
                .preferences = std::move(preferences),
            };
            const auto normalized = codec->settingsBody(local);
            if (!normalized) {
                log("could not retain removed device Settings", true);
                return;
            }
            retained = normalized.value();
        }
        localSettingsBody = retained;
        emit(LocalSettingsUpdated{std::move(retained)});
    }

    void rememberAppliedSettings(const wire::DecodedSettings& value) {
        // A confirmed table can be adopted without another wire reply. Retain
        // that complete table in our sender role, rather than losing its newer
        // revision/preferences or caching the remote sender's channel as ours.
        const auto own = std::find_if(value.rows.begin(), value.rows.end(), [&](const auto& row) {
            return row.channel == config.localChannel && row.hostName == config.localHostName;
        });
        if (own == value.rows.end())
            return;
        auto identity = codec->identity();
        identity.keyboard = value.keyboardIdentity.value_or(Bytes{});
        const auto writer = wire::ProtocolContext::create(std::move(identity));
        if (!writer)
            return;
        const wire::SettingsPacket local{
            .localHostName = config.localHostName,
            .localChannel = config.localChannel,
            .localKeyboardChannel = own->keyboardChannel,
            .peerHostName = {},
            .counter = value.counter,
            .localEnabled = own->enabled != 0,
            .templateRows = value.rows,
            .preferences = value.preferences,
        };
        if (const auto body = writer.value().settingsBody(local))
            rememberSettings(body.value());
    }

    Result<Bytes> initialSettingsBody() {
        wire::SettingsPacket settings{
            .localHostName = config.localHostName,
            .localChannel = config.localChannel,
            .localKeyboardChannel = config.localKeyboardChannel,
            .peerHostName = {},
            .counter = std::max(state.lastSettingsCounter, state.peer.settingsCounter),
            .templateRows = {},
        };
        const auto retained = decodedSettingsBody(localSettingsBody);
        if (!retained)
            return codec->settingsBody(settings);
        // A retained snapshot is Settings history, never a saved peer. Do not
        // silently transplant a topology between different local host/slot roles.
        if (retained->senderChannel != config.localChannel || retained->rows.size() != 3)
            return Error(ErrorCode::Protocol, "retained device Settings require explicit channel migration");
        auto rows = retained->rows;
        const auto own = std::find_if(rows.begin(), rows.end(), [&](const auto& row) {
            return row.channel == config.localChannel;
        });
        if (own == rows.end() || (!own->hostName.empty() && own->hostName != config.localHostName))
            return Error(ErrorCode::Protocol, "retained device Settings local hostname/slot mismatch");
        bool changed = own->hostName.empty();
        own->hostName = config.localHostName;
        auto identity = codec->identity();
        if (identity.keyboard.size() == 8 && config.localKeyboardChannel != wire::unsetSettingsKeyboardChannel()) {
            changed = changed || !retained->keyboardIdentity || *retained->keyboardIdentity != identity.keyboard ||
                      own->keyboardChannel != config.localKeyboardChannel;
            own->keyboardChannel = config.localKeyboardChannel;
        } else {
            // Lack of current HID knowledge does not erase a previously valid
            // Settings identity or authorize switching that keyboard.
            identity.keyboard = retained->keyboardIdentity.value_or(Bytes{});
        }
        settings.localKeyboardChannel = own->keyboardChannel;
        settings.localEnabled = own->enabled != 0;
        settings.counter = retained->counter + static_cast<std::uint32_t>(changed);
        settings.templateRows = std::move(rows);
        settings.preferences = retained->preferences;
        const auto writer = wire::ProtocolContext::create(std::move(identity));
        if (!writer)
            return writer.error();
        return writer.value().settingsBody(settings);
    }
    Result<Bytes> settingsFrame(const std::vector<wire::SettingsRow>& rows, const SettingsReplyParameters& reply,
                                 const Bytes& receivedTail,
                                 std::optional<wire::SettingsPreferences> preferences = {}) {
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
            .preferences = std::move(preferences),
        };
        auto body = codec->settingsBody(settings);
        if (!body)
            return body.error();
        return device(body.value(), wire::DevicePacketProfile::Settings,
                       config.keyboardLinkTail.empty() ? receivedTail : config.keyboardLinkTail);
    }

    bool completeUpdateTopology(const wire::DecodedSettings& settings) const {
        if (settings.rows.size() != 3 || config.localChannel == state.peerChannel || state.peerHostName.empty())
            return false;
        bool local = false, peer = false;
        for (std::size_t i = 0; i < settings.rows.size(); ++i) {
            const auto& row = settings.rows[i];
            if (row.isCompact || row.channel == wire::unsetSettingsKeyboardChannel() ||
                row.hostName.find("--remove") != std::string::npos)
                return false;
            for (std::size_t j = 0; j < i; ++j) {
                const auto& previous = settings.rows[j];
                if (row.channel == previous.channel ||
                    (!row.hostName.empty() && row.hostName == previous.hostName))
                    return false;
            }
            local = local || (row.hostName == config.localHostName && row.channel == config.localChannel);
            peer = peer || (row.hostName == state.peerHostName && row.channel == state.peerChannel);
        }
        return local && peer;
    }

    Result<Bytes> explicitSettingsFrame(std::optional<bool> enabled, std::optional<std::uint32_t> counter = {}) {
        // Ordinary replies have their own wire policy. For explicit edits, keep
        // the latest complete peer table even when no further reply was due.
        auto snapshot = receivedSettingsSnapshot ? receivedSettingsSnapshot : decodedSettingsBody(localSettingsBody);
        if (!snapshot || !completeUpdateTopology(*snapshot))
            return Error(ErrorCode::Protocol, "complete peer Settings snapshot unavailable");
        const auto& rows = snapshot->rows;
        const auto local = std::find_if(rows.begin(), rows.end(), [&](const auto& row) {
            return row.hostName == config.localHostName;
        });
        const auto peer = std::find_if(rows.begin(), rows.end(), [&](const auto& row) {
            return row.hostName == state.peerHostName;
        });
        auto preferences = snapshot->preferences;
        if (!enabled && (config.localKeyboardChannel != local->keyboardChannel ||
                         codec->identity().keyboard != snapshot->keyboardIdentity.value_or(Bytes{})))
            preferences.keyboardLink = config.localKeyboardChannel != wire::unsetSettingsKeyboardChannel() &&
                                       !codec->identity().keyboard.empty();
        const wire::SettingsPacket settings{
            .localHostName = config.localHostName,
            .localChannel = config.localChannel,
            .localKeyboardChannel = enabled ? local->keyboardChannel : config.localKeyboardChannel,
            .peerHostName = state.peerHostName,
            .peerChannel = state.peerChannel,
            .peerKeyboardChannel = peer->keyboardChannel,
            .counter = counter.value_or(std::max({state.lastSettingsCounter, state.peer.settingsCounter,
                                                 snapshot->counter}) + 1),
            .peerEnabled = enabled.value_or(peer->enabled != 0),
            .localEnabled = local->enabled != 0,
            .templateRows = rows,
            .preferences = std::move(preferences),
        };
        auto identity = codec->identity();
        if (enabled)
            identity.keyboard = snapshot->keyboardIdentity.value_or(Bytes{});
        const auto writer = wire::ProtocolContext::create(std::move(identity));
        if (!writer)
            return writer.error();
        const auto body = writer.value().settingsBody(settings);
        if (!body)
            return body.error();
        return device(body.value(), wire::DevicePacketProfile::Settings, config.keyboardLinkTail);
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

    void connectedDevice(const Bytes& payload, bool serverConnect = false) {
        const auto info = codec->deviceConnect(payload);
        if (!info)
            log("DeviceConnect rejected: " + info.error().message(), true);
        if (info && serverConnect && config.mode == SessionMode::FreshPairing &&
            negotiation.initialSettingsSent && state.peerChannelKnown &&
            info.value().hostName == state.peerHostName && info.value().channel == state.peerChannel)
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
        if (info && serverConnect && config.mode == SessionMode::FreshPairing &&
            !negotiation.initialSettingsSent) {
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
            const auto announced = decodedSettingsBody(body.value());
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

    bool receivedRemoval(const wire::DecodedSettings& incoming) {
        const auto marker = [](const auto& row) { return row.hostName == "--remove-from-flow"; };
        if (!std::ranges::any_of(incoming.rows, marker))
            return false;
        // Full authenticated tables only; do not let a malformed marker fall
        // through to a vacant-local-row reply which could resurrect old peers.
        if (!state.peerChannelKnown || (config.coordinatedPeers && (!state.peer.valid || !state.peer.confirmed)) ||
            incoming.senderChannel != state.peerChannel ||
            !codec->settingsTableBody(incoming)) {
            log("invalid selective removal table ignored", true);
            return true;
        }
        const auto own = std::ranges::find_if(incoming.rows, [&](const auto& row) {
            return row.channel == config.localChannel;
        });
        if (own == incoming.rows.end())
            return true;
        const bool ownRemoval = marker(*own);
        if (!ownRemoval && own->hostName != config.localHostName)
            return true;
        for (std::size_t i = 0; i < incoming.rows.size(); ++i) {
            const auto& row = incoming.rows[i];
            if (row.hostName.empty() || marker(row))
                continue;
            if (row.hostName.find("--remove") != std::string::npos ||
                (row.channel == state.peerChannel && row.hostName != state.peerHostName))
                return true;
            for (std::size_t j = 0; j < i; ++j)
                if (incoming.rows[j].hostName == row.hostName)
                    return true;
        }
        auto current = decodedSettingsBody(localSettingsBody);
        if (receivedSettingsSnapshot && (!current || receivedSettingsSnapshot->counter > current->counter))
            current = receivedSettingsSnapshot;
        const auto revision = std::max(state.lastSettingsCounter,
            std::max(state.peer.settingsCounter, current ? current->counter : 0));
        // Native classifies own-removal BEFORE its unsigned revision gate.
        // Stale remote markers do not replace the current named remote rows.
        if (incoming.counter < revision && !ownRemoval)
            return true;
        if (incoming.counter < revision && !current) {
            log("stale own removal lacks retained current Settings; refusing invented history", true);
            return true;
        }
        auto applied = incoming.counter < revision ? *current : incoming;
        SettingsRemovalApplied notification{.localGroup = ownRemoval, .removedRows = {}, .localBody = {}};
        bool removesSender = false;
        for (auto& row : applied.rows) {
            if (!ownRemoval && !marker(row))
                continue;
            if (row.channel == state.peerChannel)
                removesSender = true;
            if (row.channel != config.localChannel) {
                auto identity = row;
                identity.hostName.clear();
                if (current) {
                    const auto previous = std::ranges::find_if(current->rows, [&](const auto& prior) {
                        return prior.channel == row.channel && !marker(prior);
                    });
                    if (previous != current->rows.end())
                        identity.hostName = previous->hostName;
                }
                if (row.channel == state.peerChannel)
                    identity.hostName = state.peerHostName;
                notification.removedRows.push_back(std::move(identity));
            }
            row.hostName = row.channel == config.localChannel ? config.localHostName : "";
        }
        applied.senderChannel = config.localChannel;
        const auto body = codec->settingsTableBody(applied);
        if (!body)
            return true;
        state.lastSettingsCounter = applied.counter;
        receivedSettingsSnapshot.reset();
        localSettingsBody = body.value();
        notification.localBody = body.value();
        // Scope accompanies the normalized table. Never translate a third-row
        // removal into ForgetPeer(sender). No canonical marker echo/counter.
        emit(notification);
        emit(LocalSettingsUpdated{body.value()});
        if (ownRemoval || removesSender) {
            cancelSwitch();
            emit(CancelDeviceSwitches{});
            if (config.coordinatedPeers) {
                state.removed = true;
                state.readiness.remove();
            } else {
                removed();
            }
        }
        return true;
    }

    bool settingsHeld = false;
    void receivedSettings(const Bytes& payload, const Bytes& devicePayload) {
        const auto localCounter = std::max(state.lastSettingsCounter, state.peer.settingsCounter);
        state.settingsReceived = true;
        const auto decoded = codec->settings(payload);
        if (decoded && receivedRemoval(decoded.value()))
            return;
        if (settingsHeld || (config.coordinatedPeers && decoded &&
            !sink(SessionAction(CheckSettingsTopology{decoded.value()}))))
            return;
        if (decoded && decoded.value().senderChannel == state.peerChannel && completeUpdateTopology(decoded.value())) {
            const auto retained = decodedSettingsBody(localSettingsBody);
            if ((!retained || decoded.value().counter >= retained->counter) &&
                (!receivedSettingsSnapshot || decoded.value().counter >= receivedSettingsSnapshot->counter))
                receivedSettingsSnapshot = decoded.value();
        }
        if (decoded)
            keyboard(decoded.value());
        else
            log("Settings payload rejected: " + decoded.error().message(), true);
        if (!inbound() && payload == negotiation.lastPayload) {
            log("received duplicate outbound SettingsPacket; ignoring retransmit");
            return;
        }
        if (!inbound())
            negotiation.lastPayload = payload;
        state.lastSettingsCounter = codec->settingsCounter(payload).valueOr(state.lastSettingsCounter);
        const auto rows = decoded ? decoded.value().rows : std::vector<wire::SettingsRow>{};
        log("Settings topology counter=" + std::to_string(state.lastSettingsCounter) +
            " rows=" + std::to_string(rows.size()));
        for (const auto& row : rows) {
            const char* role = row.hostName == config.localHostName ? "local"
                             : row.hostName == state.peerHostName ? "peer"
                             : row.hostName.empty() ? "empty" : "other";
            log(std::string("Settings row role=") + role + " channel=" + std::to_string(row.channel) +
                " keyboardChannel=" + std::to_string(row.keyboardChannel) +
                " enabled=" + std::to_string(row.enabled));
        }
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
                if (decoded)
                    rememberSettings(wire::makeFarsPacket("SettingsPacket", 1, payload), true);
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
                                                state.peer.confirmed, static_cast<int>(state.settingsReplies),
                                                {.senderChannel = decoded ? std::optional(decoded.value().senderChannel)
                                                                          : std::nullopt,
                                                 .localCounter = localCounter,
                                                 .localRowReplied = negotiation.localRowReplied,
                                                 .peerFlowEnabled = decoded && decoded.value().preferences.on});
        if (plan.action == OutboundSettingsPlan::Action::DeferProvisional ||
            plan.action == OutboundSettingsPlan::Action::Defer) {
            if (negotiation.localRowReplied)
                state.lastSettingsCounter = std::max(state.lastSettingsCounter, localCounter);
            log("outbound Settings deferred: peer rows not confirmed");
        }
        if (plan.action == OutboundSettingsPlan::Action::RemoveFromFlow) {
            if (decoded)
                rememberSettings(wire::makeFarsPacket("SettingsPacket", 1, payload), true);
            removed();
            return;
        }
        if (plan.action == OutboundSettingsPlan::Action::ReconcileLocalRow) {
            state.readiness.requireConfirmedHandoff();
            if (!send(settingsFrame(rows, plan.reply, tail, decoded.value().preferences), SendFrame::Kind::Settings,
                      SendFailurePolicy::KeepSession))
                return;
            ++state.settingsReplies;
            negotiation.localRowReplied = true;
            state.lastSettingsCounter = plan.reply.counter.value();
            if (state.peer.valid) {
                auto provisional = state.peer;
                provisional.settingsCounter = state.lastSettingsCounter;
                static_cast<void>(persist(provisional));
            }
            log("sent vacant-local-row Settings reconciliation counter=" +
                std::to_string(state.lastSettingsCounter) + "; waiting for peer confirmation");
            // Sending our own row is not remote confirmation, pairing completion,
            // ownership, or permission to switch a device.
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
                if (!timers.savedSettingsRepliedAt)
                    timers.savedSettingsRepliedAt = time.monotonic;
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
            if (decoded)
                rememberAppliedSettings(decoded.value());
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
            if (config.coordinatedPeers &&
                (!state.localSwitchPending || packet.payload.size() < 4 ||
                 wire::readU32BeAt(packet.payload, 0) != state.peerChannel))
                return; // An unsolicited/misdirected ACK cannot choose another physical slot.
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
        if (state.removed)
            return;
        const auto& klass = parsed.klass();
        if (klass == "DeviceDataPacket") {
            const auto inner = codec->devicePacket(parsed.payload(), config.bootstrapId, config.bootstrapKey);
            if (!inner) {
                log("DeviceData rejected: " + inner.error().message(), true);
                return;
            }
            if (inner.value().klass == "ClientDeviceConnectPacket" ||
                (!inbound() && inner.value().klass == "ServerDeviceConnectPacket")) {
                log("received DeviceData(" + inner.value().klass + ")");
                connectedDevice(inner.value().payload, inner.value().klass == "ServerDeviceConnectPacket");
            } else if (inner.value().klass == "SettingsPacket") {
                log("received DeviceData(SettingsPacket)");
                receivedSettings(inner.value().payload, parsed.payload());
            } else if (inner.value().klass == "InitiateFlowPacket" || inner.value().klass == "SetCurrentHostPacket")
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
        if (!wire::parseMarconiFrame(raw, &decoded)) {
            log("Flow frame rejected: invalid Marconi envelope", true);
            return;
        }
        const bool boot = decoded.keyId == config.bootstrapId;
        if (!boot && (keyId.empty() || decoded.keyId != keyId)) {
            log("Flow frame rejected: unknown key identifier", true);
            return;
        }
        if (!wire::decryptAesGcm(decoded, boot ? config.bootstrapKey : static_cast<const Bytes&>(key), &plaintext)) {
            log("Flow frame rejected: authentication failed", true);
            return;
        }
        auto parsed = wire::parsePlaintextFarsPacket(plaintext);
        if (parsed.parsed())
            timers.lastReceivedUnixSeconds = time.unixSeconds;
        else
            log("Flow frame rejected: invalid FARS packet", true);
        if (boot)
            bootstrap(parsed);
        else {
            if (parsed.parsed())
                timers.lastSessionFrameAt = time.monotonic;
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
        const auto handshake = handshakeDeadline();
        if ((handshake && now.monotonic >= *handshake) ||
            (timers.partialFrameSince && now.monotonic - *timers.partialFrameSince >= config.partialFrameTimeout)) {
            log(handshake && now.monotonic >= *handshake ? "Flow handshake readiness timed out"
                                                       : "Flow partial frame timed out", true);
            stop();
            return false;
        }
        if (const auto deadline = idleDeadline(); deadline && now.monotonic >= *deadline) {
            log("Flow established session stopped receiving authenticated traffic", true);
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
    std::optional<Clock::time_point> idleDeadline() const {
        if (!state.readiness.ready() || config.establishedIdleTimeout.count() <= 0 || !timers.lastSessionFrameAt)
            return std::nullopt;
        return *timers.lastSessionFrameAt + config.establishedIdleTimeout;
    }
    std::optional<Clock::time_point> handshakeDeadline() const {
        const auto identifyBy = timers.startedAt + config.handshakeTimeout;
        if (!state.peerChannelKnown)
            return identifyBy;
        if (!config.coordinatedPeers || !saved() || !state.peer.confirmed || state.readiness.ready() || state.removed)
            return std::nullopt;
        if (!timers.savedSettingsRepliedAt)
            return identifyBy;
        // A saved outbound reconnect stays passive after its Settings reply.
        // Give Windows several heartbeat intervals for its first heartbeat or
        // owner announcement instead of expiring at one interval from TCP start.
        return std::max(identifyBy, *timers.savedSettingsRepliedAt + 3 * config.heartbeatInterval);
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
void FlowSession::holdSettingsEdits(bool hold) { impl_->settingsHeld = hold; }
FlowSession::FlowSession(FlowSession&&) noexcept = default;
FlowSession& FlowSession::operator=(FlowSession&&) noexcept = default;

Result<SessionProgress> FlowSession::begin(SessionTime time) {
    return start(time).transform([](bool connected) {
        return connected ? SessionProgress::Connected : SessionProgress::Closed;
    });
}
Result<SessionProgress> FlowSession::processInput(ByteView bytes, SessionTime time) {
    return receive(bytes, time).transform([](bool connected) {
        return connected ? SessionProgress::Connected : SessionProgress::Closed;
    });
}
Result<SessionProgress> FlowSession::advance(SessionTime time, TickMode mode) {
    return tick(time, mode).transform([](bool connected) {
        return connected ? SessionProgress::Connected : SessionProgress::Closed;
    });
}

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
Result<SwitchSubmission> FlowSession::submitSwitch(SwitchRequest request, SessionTime time) {
    return impl_->call<SwitchSubmission>([&]() -> Result<SwitchSubmission> {
        if (!impl_->enabled || !impl_->state.peer.enabled || impl_->keyId.empty())
            return Error(ErrorCode::NotConnected, "Flow switching is disabled or keys are unavailable");
        if (request.direction > 1 || !std::isfinite(request.position) || request.position < 0 || request.position > 1 ||
            request.count < 1 || request.count > 10)
            return Error(ErrorCode::InvalidArgument, "invalid Flow switch position/count");
        impl_->time = time;
        if ((!impl_->inbound() && !impl_->state.readiness.ownerHandshakeObserved()) ||
            (request.notBefore && time.monotonic < *request.notBefore)) {
            impl_->switching.queuedRequest = request;
            return SwitchSubmission::Deferred;
        }
        return impl_->sendSwitch(request) ? SwitchSubmission::FramesAccepted : SwitchSubmission::TransportRejected;
    });
}
Result<bool> FlowSession::requestSwitch(SwitchRequest request, SessionTime time) {
    return submitSwitch(request, time).transform([](SwitchSubmission outcome) {
        return outcome != SwitchSubmission::TransportRejected;
    });
}
Result<PeerSettingsOutcome> FlowSession::updatePeerSettings(bool enabled, std::optional<std::uint32_t> counter) {
    return impl_->call<PeerSettingsOutcome>([&]() -> Result<PeerSettingsOutcome> {
        if (!impl_->state.peerChannelKnown || impl_->keyId.empty())
            return Error(ErrorCode::NotConnected, "Flow peer channel/keys unavailable");
        const auto frame = impl_->explicitSettingsFrame(enabled, counter);
        if (!frame)
            return frame.error();
        if (!impl_->send(frame, SendFrame::Kind::Settings, SendFailurePolicy::KeepSession))
            return Error(ErrorCode::Io, "failed to send peer Settings");
        impl_->receivedSettingsSnapshot.reset();
        impl_->state.peer.enabled = enabled;
        const auto sent = impl_->decodedSettingsBody(impl_->localSettingsBody);
        impl_->state.lastSettingsCounter = sent->counter;
        impl_->state.peer.settingsCounter = sent->counter;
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
        const auto frame = impl_->explicitSettingsFrame({});
        if (!frame)
            return frame.error();
        if (!impl_->send(frame, SendFrame::Kind::Settings, SendFailurePolicy::KeepSession))
            return Error(ErrorCode::Io, "failed to refresh peer Settings");
        impl_->receivedSettingsSnapshot.reset();
        impl_->state.lastSettingsCounter = impl_->decodedSettingsBody(impl_->localSettingsBody)->counter;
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
Result<bool> FlowSession::useLocalSettingsSnapshot(const Bytes& body) {
    return impl_->call([&]() -> Result<bool> {
        const auto decoded = impl_->decodedSettingsBody(body);
        if (!decoded || decoded->senderChannel != impl_->config.localChannel ||
            !impl_->completeUpdateTopology(*decoded))
            return Error(ErrorCode::Protocol, "incompatible shared device Settings snapshot");
        const auto local = impl_->decodedSettingsBody(impl_->localSettingsBody);
        if ((local && decoded->counter < local->counter) ||
            (impl_->receivedSettingsSnapshot && decoded->counter < impl_->receivedSettingsSnapshot->counter))
            return Error(ErrorCode::Protocol, "stale shared device Settings snapshot");
        impl_->localSettingsBody = body;
        impl_->receivedSettingsSnapshot.reset();
        return true;
    });
}
Result<bool> FlowSession::sendSettingsSnapshot(const Bytes& body) {
    return impl_->call([&]() -> Result<bool> {
        const auto decoded = impl_->decodedSettingsBody(body);
        if (!decoded || decoded->senderChannel != impl_->config.localChannel ||
            !impl_->state.peerChannelKnown || impl_->keyId.empty() ||
            decoded->counter < impl_->state.lastSettingsCounter)
            return Error(ErrorCode::Protocol, "invalid/stale coordinated Settings broadcast");
        const auto own = std::ranges::find_if(decoded->rows, [&](const auto& row) {
            return row.channel == impl_->config.localChannel && row.hostName == impl_->config.localHostName;
        });
        if (own == decoded->rows.end() || !impl_->codec->settingsTableBody(*decoded))
            return Error(ErrorCode::Protocol, "coordinated Settings lacks the local host");
        impl_->preparedSettingsBody.clear();
        const auto frame = impl_->codec->deviceFrame(body, impl_->slot(), wire::DevicePacketProfile::Settings,
            impl_->config.bootstrapId, impl_->config.bootstrapKey, impl_->keyId, impl_->key,
            impl_->config.keyboardLinkTail);
        if (!impl_->send(frame, SendFrame::Kind::Settings, SendFailurePolicy::KeepSession))
            return Error(ErrorCode::Io, "failed to queue coordinated Settings");
        impl_->state.lastSettingsCounter = decoded->counter;
        impl_->receivedSettingsSnapshot.reset();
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
    if (const auto handshake = impl_->handshakeDeadline())
        include(*handshake);
    if (impl_->timers.partialFrameSince)
        include(*impl_->timers.partialFrameSince + impl_->config.partialFrameTimeout);
    if (const auto idle = impl_->idleDeadline())
        include(*idle);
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
