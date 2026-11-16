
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
#include "logi/flow/cli/SessionRuntimeConfig.hpp"
#include "logi/flow/session/FlowSession.hpp"

#include <cstdint>
#include <functional>
#include <iosfwd>
#include <string>

namespace logi::flow::cli {

class DeviceSettingsState;

struct SessionRuntimeContext {
    const SessionRuntimeConfig& config;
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

    // Reloadable values: deliberately not copied into the startup config.
    const std::uint32_t& localKeyboardChannel;
    const Bytes& keyboardLinkTail;
    PeerConnectionState& connection;
    std::string& error;

    const logi::flow::cli::Clock::time_point& daemonStart;

    std::ostream& out;
    std::ostream& err;
    std::function<bool(const logi::flow::cli::PersistedPeerState&)> saveKnownPeerState;
    std::function<void(const Bytes&)> observeKeyboardIdentity;
    std::function<Bytes()> keyboardSerialIdentity;
    DeviceSettingsState* deviceSettings = nullptr;
};

[[nodiscard]] session::SessionConfig makeSessionConfig(const SessionRuntimeContext& context, session::SessionMode mode,
                                                       const std::string& address);
[[nodiscard]] session::HostStateUpdate sessionHostState(const SessionRuntimeContext& context,
                                                        std::uint32_t lastSettingsCounter);
[[nodiscard]] int sessionWaitMs(const session::FlowSession& protocol, bool outputPending, int maximumWaitMs);
void forgetSessionPeer(SessionRuntimeContext& context, const PersistedPeerState& removed);

}  // namespace logi::flow::cli
