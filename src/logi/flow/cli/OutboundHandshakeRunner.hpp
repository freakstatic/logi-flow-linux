
#pragma once

#include "logi/flow/cli/AdvertisingState.hpp"
#include "logi/flow/cli/ClipboardSyncState.hpp"
#include "logi/flow/cli/CliTypes.hpp"
#include "logi/flow/cli/DiscoveryProcessor.hpp"
#include "logi/flow/cli/HIDHostSwitcher.hpp"
#include "logi/flow/cli/OutboundSessionState.hpp"
#include "logi/flow/cli/PeerFlowState.hpp"
#include "logi/flow/cli/PeerState.hpp"
#include "logi/flow/cli/PreSessionControlHandler.hpp"
#include "logi/flow/cli/PresenceBroadcaster.hpp"

#include <cstdint>
#include <functional>
#include <iosfwd>
#include <string>

namespace logi::flow::cli {

struct OutboundHandshakeContext {
    // --- sockets ---
    int udpFd = -1;
    int udpPeerFd = -1;

    // --- long-lived state ---
    logi::flow::cli::PersistedPeerState& peerState;
    AdvertisingState& adState;
    OutboundSessionState& outboundSession;
    PreSessionControlHandler& preSessionControl;
    PresenceBroadcaster& presence;
    DiscoveryProcessor& discovery;
    PeerFlowState& peerFlow;
    HIDHostSwitcher& hidSwitcher;
    ClipboardSyncState& clipboardState;

    // --- mutable command state ---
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

    // --- immutable command config ---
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

    // --- timeout policy ---
    std::int64_t outboundTcpConnectMs = 3000;
    std::int64_t flowSocketReadMs = 1000;
    std::int64_t initiateFlowRetryMs = 75;
    std::int64_t outboundHandshakeTimeoutMs = 15000;
    std::int64_t outboundUdpPollMs = 10;
    std::int64_t pairAfterRemoveTimeoutMs = kPairAfterRemoveTimeoutMs;

    // --- output/callbacks ---
    std::ostream& out;
    std::ostream& err;
    std::function<bool(const logi::flow::cli::PersistedPeerState&)> saveKnownPeerState;
    std::function<void(const Bytes&)> observeKeyboardIdentity;
};

// Runs the daemon-initiated TCP Flow handshake while the main serve-peer
// command is idle or reconnecting.  The context keeps cross-session
// mutations explicit at the call boundary.
class OutboundHandshakeRunner {
public:
    explicit OutboundHandshakeRunner(OutboundHandshakeContext& context) : context_{context} {}

    int run(const std::string& targetIp);

private:
    [[nodiscard]] std::uint32_t localFlowSlot() const noexcept;
    [[nodiscard]] bool udpReadable() const;

    OutboundHandshakeContext& context_;
};

}  // namespace logi::flow::cli
