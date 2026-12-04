#pragma once

#include "logi/flow/lib/protocol/ProtocolContext.hpp"
#include "logi/flow/lib/session/FlowOwnership.hpp"
#include "logi/flow/lib/session/SessionReadiness.hpp"
#include "logi/flow/lib/session/SessionSettings.hpp"

#include <chrono>
#include <functional>
#include <memory>
#include <variant>

namespace logi::flow::session {

using lib::Bytes;
using lib::ByteView;
using Clock = std::chrono::steady_clock;

struct SessionTime {
    Clock::time_point monotonic;
    std::int64_t unixSeconds = 0;
    [[nodiscard]] static SessionTime now();
};

enum class SessionMode {
    Inbound,
    SavedReconnect,
    FreshPairing,
    PostRemovePairing
};
enum class TickMode {
    TransportIdle,
    TransportBusy
};
enum class PeerSettingsOutcome {
    Applied,
    AppliedButNotPersisted
};

enum class SessionProgress {
    Connected,
    Closed
};

enum class SwitchSubmission {
    Deferred,
    FramesAccepted,
    TransportRejected
};

struct SessionConfig {
    SessionMode mode = SessionMode::Inbound;
    std::string localHostName;
    std::uint32_t localChannel = 0;
    std::uint32_t localKeyboardChannel = lib::unsetSettingsKeyboardChannel();
    lib::ProtocolIdentity identity;

    Bytes keyboardSerialIdentity;
    Bytes keyboardLinkTail;
    Bytes bootstrapId;
    Bytes bootstrapKey;
    PeerState peer;
    FlowOwnership initialOwnership;
    std::string remoteAddress;
    std::chrono::milliseconds handshakeTimeout{15000};
    std::chrono::milliseconds partialFrameTimeout{30000};
    std::chrono::milliseconds heartbeatInterval{15000};
    std::chrono::milliseconds switchRetryInterval{75};

    Bytes localSettingsBody;

    bool coordinatedPeers = false;

    std::chrono::milliseconds establishedIdleTimeout{};
};

struct SendFrame {
    enum class Kind {
        Bootstrap,
        Connect,
        Settings,
        Heartbeat,
        Owner,
        InitiateFlow,
        SetCurrentHost,
        Removal,
        Clipboard
    };
    Bytes bytes;
    Kind kind;
};
struct PersistPeer {
    PeerState peer;
};
struct ForgetPeer {
    PeerState peer;
};
struct LocalSettingsUpdated {
    Bytes body;
};
struct SettingsRemovalApplied {
    bool localGroup = false;

    std::vector<lib::SettingsRow> removedRows;
    Bytes localBody;
};
struct CheckSettingsTopology {
    lib::DecodedSettings settings;
};
struct Diagnostic {
    bool error = false;
    std::string message;
};
struct DeviceConnected {
    std::string hostName;
    std::uint32_t channel = 0;
};
struct KeyboardMapping {
    std::uint32_t channel = lib::unsetSettingsKeyboardChannel();
};
struct KeyboardIdentityLearned {
    Bytes identity;
};
struct PeerFlowMove {
    std::uint32_t direction = 0;
    float position = 0;
};
struct SwitchAcknowledged {
    std::uint32_t target = 0;
};
struct SwitchDevice {
    enum class Source {
        Optimistic,
        PeerInitiate,
        Acknowledgement
    };
    std::uint32_t channel = 0;
    bool toPeer = false;
    Source source = Source::Acknowledgement;
    std::uint64_t requestTag = 0;
};
struct CancelDeviceSwitches {};
struct PeerSwitchSignal {
    bool initiate = false;
};
struct ClipboardPacket {
    lib::FarsPacket packet;
};
struct SessionEvent {
    enum class Kind {
        PeerUpdated,
        SettingsFinalized,
        PairingReplied,
        OwnerHandshake,
        PairingPhaseComplete,
        Closed
    };
    Kind kind;
};
using SessionAction = std::variant<SendFrame, PersistPeer, ForgetPeer, Diagnostic, DeviceConnected, KeyboardMapping,
                                   KeyboardIdentityLearned, PeerFlowMove, SwitchAcknowledged, SwitchDevice,
                                   CancelDeviceSwitches, PeerSwitchSignal, ClipboardPacket, SessionEvent,
                                   LocalSettingsUpdated, SettingsRemovalApplied, CheckSettingsTopology>;

using SessionSink = std::function<bool(const SessionAction&)>;

struct SessionSnapshot {
    bool connected = false;
    bool active = false;
    bool phaseComplete = false;
    bool removed = false;
    bool peerChannelKnown = false;
    bool localSwitchPending = false;
    std::string peerHostName;
    std::uint32_t peerChannel = 0;
    std::uint32_t peerKeyboardChannel = lib::unsetSettingsKeyboardChannel();
    std::uint32_t lastSettingsCounter = 0;
    unsigned frames = 0;
    unsigned settingsReplies = 0;
    bool settingsReceived = false;
    PeerState peer;
    SessionReadiness readiness{SessionReadiness::Mode::Inbound};
};

struct SwitchRequest {
    std::uint32_t direction = 0;
    float position = 0.55F;
    int count = 1;
    bool adaptiveRetry = true;
    bool suppressOptimisticSwitch = false;
    std::optional<Clock::time_point> notBefore;
    std::uint64_t tag = 0;
};

struct HostStateUpdate {
    PeerState peer;
    std::uint32_t localKeyboardChannel = lib::unsetSettingsKeyboardChannel();
    Bytes keyboardLinkTail;
    Bytes keyboardIdentity;
    Bytes keyboardSerialIdentity;
    std::optional<std::uint32_t> lastSettingsCounter;
};

class FlowSession {
public:
    FlowSession(SessionConfig config, SessionSink sink);
    ~FlowSession();
    FlowSession(FlowSession&&) noexcept;
    FlowSession& operator=(FlowSession&&) noexcept;
    FlowSession(const FlowSession&) = delete;
    FlowSession& operator=(const FlowSession&) = delete;

    [[nodiscard]] core::Result<SessionProgress> begin(SessionTime time);
    [[nodiscard]] core::Result<SessionProgress> processInput(ByteView bytes, SessionTime time);
    [[nodiscard]] core::Result<SessionProgress> advance(SessionTime time, TickMode mode = TickMode::TransportIdle);
    [[nodiscard]] core::Result<SwitchSubmission> submitSwitch(SwitchRequest request, SessionTime time);

    [[nodiscard]] core::Result<bool> start(SessionTime time);
    [[nodiscard]] core::Result<bool> receive(ByteView bytes, SessionTime time);

    [[nodiscard]] core::Result<bool> tick(SessionTime time, TickMode mode = TickMode::TransportIdle);
    [[nodiscard]] core::Result<bool> tick(SessionTime time, bool idle);
    [[nodiscard]] core::Result<bool> requestSwitch(SwitchRequest request, SessionTime time);

    [[nodiscard]] core::Result<PeerSettingsOutcome> updatePeerSettings(
        bool enabled, std::optional<std::uint32_t> counter = std::nullopt);

    [[nodiscard]] core::Result<bool> setPeerEnabled(bool enabled, std::optional<std::uint32_t> counter = std::nullopt);

    [[nodiscard]] core::Result<bool> refreshSettings();

    [[nodiscard]] core::Result<bool> useLocalSettingsSnapshot(const Bytes& body);

    [[nodiscard]] core::Result<bool> sendSettingsSnapshot(const Bytes& body);
    [[nodiscard]] std::optional<lib::DecodedSettings> horizontalSettingsSnapshot() const;
    [[nodiscard]] std::optional<bool> horizontalPeerOnRight() const;
    [[nodiscard]] core::Result<bool> setHorizontalPeerOnRight(bool right);
    void holdSettingsEdits(bool hold);
    [[nodiscard]] core::Result<bool> removePeer();
    [[nodiscard]] core::Result<bool> sendClipboard(const Bytes& innerBody);
    void close();
    void setEnabled(bool enabled);
    void observeMouse(std::optional<int> hostIndex);
    void updateHostState(HostStateUpdate update);
    void updateHostState(const PeerState& peer, std::uint32_t localKeyboardChannel, Bytes keyboardTail,
                         Bytes keyboardIdentity, Bytes serialIdentity = {},
                         std::optional<std::uint32_t> lastSettingsCounter = std::nullopt);
    [[nodiscard]] std::optional<Clock::time_point> nextDeadline() const;

    [[nodiscard]] const SessionSnapshot& snapshot() const;
    [[nodiscard]] const FlowOwnership& ownership() const;
    [[nodiscard]] FlowOwnership& ownership();
    [[nodiscard]] const lib::ProtocolIdentity& identity() const;

    [[nodiscard]] const Bytes& sessionKeyId() const;
    [[nodiscard]] const Bytes& sessionKey() const;

private:
    struct Impl;
    std::unique_ptr<Impl> _impl;
};

}
