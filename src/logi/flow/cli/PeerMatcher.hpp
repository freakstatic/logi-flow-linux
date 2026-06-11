
#pragma once

#include "logi/flow/cli/PeerState.hpp"

#include <cstdint>
#include <optional>
#include <string>

namespace logi::flow::cli {

// Peer-matching predicates for discovery, beacon, ping, and reconnect
// handling.  Centralizes comparisons against persisted peer state and
// the runtime reconnect-enable flags.
//
// The struct holds references to the live session state — it
// must not outlive the PersistedPeerState or the bool flags it
// was constructed with.  Cheap to construct; just wire up the
// references at the top of the function.
struct PeerMatcher {
    const logi::flow::cli::PersistedPeerState& peerState;
    const bool& reconnectEnabled;
    const bool& savedPeerPresenceEnabled;
    const bool& savedPeerReconnectEnabled;

    // True when `discoveredChannel` is the saved peer's flow
    // channel, with tolerance for the 0-based vs 1-based
    // encoding captured Windows SettingsPacket uses.
    [[nodiscard]] bool discoveryChannelMatchesSavedPeer(std::uint32_t discoveredChannel) const;

    // True when the (address, channel, hostName) tuple could be
    // the persisted saved peer.  Matches on address (preferred)
    // or, failing that, on hostName + channel.
    [[nodiscard]] bool savedPeerMatchesDiscovery(const std::string& address,
                                                 const std::optional<std::uint32_t>& channel,
                                                 const std::string& hostName = std::string{}) const;

    // "Discovery-class" matching: only fires when reconnect is
    // also enabled.  Used by InitiateDiscovery handling.
    [[nodiscard]] bool discoveryLooksLikeSavedPeer(const std::string& address,
                                                   const std::optional<std::uint32_t>& channel,
                                                   const std::string& hostName = std::string{}) const;

    // "Presence-class" matching: only fires when saved-peer
    // presence is also enabled.  Used by Beacon/Ping handling.
    [[nodiscard]] bool presenceLooksLikeSavedPeer(const std::string& address,
                                                  const std::optional<std::uint32_t>& channel,
                                                  const std::string& hostName = std::string{}) const;

    // "Reconnect-class" matching: only fires when saved-peer
    // reconnect is also enabled.  Used by queueSavedPeerOutbound.
    [[nodiscard]] bool reconnectLooksLikeSavedPeer(const std::string& address,
                                                   const std::optional<std::uint32_t>& channel,
                                                   const std::string& hostName = std::string{}) const;
};

}  // namespace logi::flow::cli
