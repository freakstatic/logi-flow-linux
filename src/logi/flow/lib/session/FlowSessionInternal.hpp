// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "logi/flow/lib/protocol/GlobalDataReassembler.hpp"
#include "logi/flow/lib/protocol/PlaintextPacket.hpp"
#include "logi/flow/lib/session/FlowSession.hpp"

#include <cstdint>
#include <exception>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace logi::flow::session {

namespace wire = lib;
using core::Error;
using core::ErrorCode;
using core::Result;

enum class SendFailurePolicy {
    CloseSession,
    KeepSession,
};

enum class CallRequirement {
    StartedSession,
    AnyState,
};

[[nodiscard]] inline SessionReadiness::Mode readinessMode(SessionMode mode) noexcept {
    if (mode == SessionMode::Inbound)
        return SessionReadiness::Mode::Inbound;
    return mode == SessionMode::SavedReconnect ? SessionReadiness::Mode::OutboundSaved
                                               : SessionReadiness::Mode::OutboundPairing;
}

[[nodiscard]] inline OutboundSettingsMode settingsMode(SessionMode mode) noexcept {
    if (mode == SessionMode::SavedReconnect)
        return OutboundSettingsMode::SavedReconnect;
    return mode == SessionMode::PostRemovePairing ? OutboundSettingsMode::PostRemovePairing
                                                  : OutboundSettingsMode::FreshPairing;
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
    bool settingsHeld = false;
    Bytes input;
    Bytes localSettingsBody;
    std::optional<wire::DecodedSettings> receivedSettingsSnapshot;
    Bytes preparedSettingsBody;
    Bytes keyId;
    core::SecureBytes key;
    wire::GlobalDataReassembler globals;

    Impl(SessionConfig value, SessionSink effects)
        : config(std::move(value)), sink(std::move(effects)), owner(config.initialOwnership) {
        state.peer = config.peer;
        state.peerHostName = config.peer.peerHostName;
        state.peerChannel = config.mode != SessionMode::Inbound && config.peer.valid ? config.peer.peerChannel : 0;
        state.readiness.reset(readinessMode(config.mode));
    }

    [[nodiscard]] bool inbound() const noexcept { return config.mode == SessionMode::Inbound; }
    [[nodiscard]] bool saved() const noexcept { return config.mode == SessionMode::SavedReconnect; }
    [[nodiscard]] bool postRemove() const noexcept { return config.mode == SessionMode::PostRemovePairing; }
    [[nodiscard]] std::uint32_t slot() const noexcept { return wire::flowSlotFromLocalChannel(config.localChannel); }
    [[nodiscard]] SendFailurePolicy peerReplyFailurePolicy() const noexcept {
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

    void completePhase() {
        state.phaseComplete = true;
        event(SessionEvent::Kind::PairingPhaseComplete);
    }

    // Core session lifecycle & transport framing (FlowSession.cpp)
    void cancelSwitch();
    void stop();
    bool send(const Bytes& bytes, SendFrame::Kind kind, SendFailurePolicy failure = SendFailurePolicy::CloseSession);
    bool send(Result<Bytes> bytes, SendFrame::Kind kind, SendFailurePolicy failure = SendFailurePolicy::CloseSession);
    bool persist(PeerState peer);
    Result<Bytes> device(const Bytes& body, wire::DevicePacketProfile profile, const Bytes& tail = {});
    bool confirmPending(std::uint32_t counter);
    void ownerPacket(const Bytes& payload);
    void heartbeat(const Bytes& body);
    void packet(const wire::PlaintextFarsPacket& parsed);
    void frame(const Bytes& raw);
    void publishOwner();
    bool tick(SessionTime now, TickMode mode);
    [[nodiscard]] std::optional<Clock::time_point> idleDeadline() const;
    [[nodiscard]] std::optional<Clock::time_point> handshakeDeadline() const;

    // Handshake, peer connect, and host switching (FlowSessionHandshake.cpp)
    bool begin(SessionTime now);
    void bootstrap(const wire::PlaintextFarsPacket& packet);
    void connectedDevice(const Bytes& payload, bool serverConnect = false);
    bool initiate(const SwitchRequest& request);
    bool sendSwitch(const SwitchRequest& request);
    void flushSwitch();
    void switchPacket(const wire::FarsPacket& packet);

    // Settings negotiation, horizontal placement, and removal (FlowSessionSettings.cpp)
    [[nodiscard]] std::optional<wire::DecodedSettings> decodedSettingsBody(const Bytes& body) const;
    void rememberSettings(const Bytes& body, bool removal = false);
    void rememberAppliedSettings(const wire::DecodedSettings& value);
    Result<Bytes> initialSettingsBody();
    Result<Bytes> settingsFrame(const std::vector<wire::SettingsRow>& rows, const SettingsReplyParameters& reply,
                                const Bytes& receivedTail, std::optional<wire::SettingsPreferences> preferences = {});
    [[nodiscard]] bool completeUpdateTopology(const wire::DecodedSettings& settings) const;
    [[nodiscard]] std::optional<wire::DecodedSettings> horizontalSettings() const;
    [[nodiscard]] std::pair<std::ptrdiff_t, std::ptrdiff_t> horizontalHosts(
        const wire::DecodedSettings& settings) const;
    Result<Bytes> explicitSettingsFrame(std::optional<bool> enabled, std::optional<std::uint32_t> counter = {});
    void keyboard(const wire::DecodedSettings& settings);
    void removed();
    bool receivedRemoval(const wire::DecodedSettings& incoming);
    void receivedSettings(const Bytes& payload, const Bytes& devicePayload);
    Result<bool> sendSettingsSnapshotImpl(const Bytes& body);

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

}  // namespace logi::flow::session
