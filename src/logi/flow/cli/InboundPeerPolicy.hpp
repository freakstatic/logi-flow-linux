#pragma once

#include "logi/flow/cli/AdvertisingState.hpp"
#include "logi/flow/cli/PeerConnectionState.hpp"
#include "logi/flow/cli/PeerState.hpp"
#include "logi/flow/cli/SessionRuntimeConfig.hpp"

#include <functional>
#include <iosfwd>
#include <string>

namespace logi::flow::cli {

enum class InboundAdmission {
    Accepted,
    RejectedRemovalGuard,
    RejectedUnknownPeer
};

// Daemon policy for an already-accepted TCP endpoint, not protocol authentication
// or readiness. Borrows live daemon state; owns no sockets and changes no guards.
struct InboundPeerPolicy {
    const SessionRuntimeConfig& config;
    const std::string& peerAddress;  // Startup --peer restriction.
    const PeerConnectionState& connection;
    const PersistedPeerState& peer;
    const AdvertisingState& advertising;
    Clock::time_point daemonStart;
    std::ostream& out;
    std::function<PersistedPeersState(const std::string&)> loadSavedPeers;

    // Removal guard wins even for known peers. Otherwise a current/saved address
    // is allowed, or an unknown address needs an eligible, restricted pairing
    // window. Reload saved peers only when the live peer does not match.
    // The caller must close rejected sockets before accepting another endpoint.
    [[nodiscard]] InboundAdmission evaluate(const std::string& address) const;
};

}  // namespace logi::flow::cli
