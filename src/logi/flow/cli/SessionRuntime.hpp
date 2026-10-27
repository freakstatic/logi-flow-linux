
#pragma once

#include "logi/flow/cli/AdvertisingState.hpp"
#include "logi/flow/cli/CliTypes.hpp"
#include "logi/flow/cli/ClipboardSyncState.hpp"
#include "logi/flow/cli/DiscoveryProcessor.hpp"
#include "logi/flow/cli/HIDHostSwitcher.hpp"
#include "logi/flow/cli/OutboundSessionState.hpp"
#include "logi/flow/cli/PeerFlowState.hpp"
#include "logi/flow/cli/PeerState.hpp"
#include "logi/flow/cli/PreSessionControlHandler.hpp"
#include "logi/flow/cli/PresenceBroadcaster.hpp"
#include "logi/flow/session/FlowSession.hpp"

#include <cstdint>
#include <functional>
#include <iosfwd>
#include <string>

namespace logi::flow::cli {

struct SessionRuntimeContext {
    int udpFd = -1;
    int udpPeerFd = -1;

    logi::flow::cli::PersistedPeerState& peerState;
    AdvertisingState& adState;
    OutboundSessionState& outboundSession;
    PreSessionControlHandler& preSessionControl;
    PresenceBroadcaster& presence;
    DiscoveryProcessor& discovery;
    PeerFlowState& peerFlow;
    HIDHostSwitcher& hidSwitcher;
    ClipboardSyncState& clipboardState;

    const int& localChannel;
    const std::uint32_t& localKeyboardChannel;
    const Bytes& keyboardLinkTail;
    bool& reconnectEnabled;
    bool& savedPeerPresenceEnabled;
    bool& savedPeerReconnectEnabled;
    bool& postRemovePairingSessionActive;
    std::string& advertisePeerAddress;
    std::string& pendingOutboundPeer;
    bool& queuedSavedPeerOutbound;
    std::string& error;

    const bool& runForever;
    const bool& manualAdvertise;
    const bool& noReconnect;
    const std::string& localHostName;
    const std::string& stateFile;
    const std::string& lastPeerFile;
    const std::string& removeGuardFile;
    const Bytes& bootstrapKeyId;
    const Bytes& bootstrapKey;
    const logi::flow::cli::Clock::time_point& daemonStart;

    std::int64_t outboundTcpConnectMs = 3000;
    std::int64_t flowSocketReadMs = 1000;
    std::int64_t initiateFlowRetryMs = 75;
    std::int64_t outboundHandshakeTimeoutMs = 15000;
    std::int64_t outboundUdpPollMs = 10;
    std::int64_t pairAfterRemoveTimeoutMs = kPairAfterRemoveTimeoutMs;

    std::ostream& out;
    std::ostream& err;
    std::function<bool(const logi::flow::cli::PersistedPeerState&)> saveKnownPeerState;
    std::function<void(const Bytes&)> observeKeyboardIdentity;
    std::function<Bytes()> keyboardSerialIdentity;
};

[[nodiscard]] session::SessionConfig makeSessionConfig(const SessionRuntimeContext& context, session::SessionMode mode,
                                                       const std::string& address);
[[nodiscard]] session::HostStateUpdate sessionHostState(const SessionRuntimeContext& context,
                                                        std::uint32_t lastSettingsCounter);
[[nodiscard]] int sessionWaitMs(const session::FlowSession& protocol, bool outputPending, int maximumWaitMs);
void forgetSessionPeer(SessionRuntimeContext& context, const PersistedPeerState& removed);

}  // namespace logi::flow::cli
