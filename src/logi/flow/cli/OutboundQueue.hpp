
#pragma once

#include "logi/flow/cli/AdvertisingState.hpp"
#include "logi/flow/cli/CliTypes.hpp"
#include "logi/flow/cli/PeerMatcher.hpp"
#include "logi/flow/cli/PeerState.hpp"

#include <cstdint>
#include <optional>
#include <ostream>
#include <string>

namespace logi::flow::cli {
// Minimum gap between two saved-peer outbound handshakes (ms).
constexpr std::int64_t kSavedPeerOutboundDebounceMs = 5000;

// Outbound-queueing decisions for saved-peer reconnect and pairing
// cycles.  Owns the policy that turns discovery/beacon/ping events
// into a single pending outbound TCP handshake.
//
// The struct holds references to the live session state it
// inspects/mutates — must not outlive any of them.
struct OutboundQueue {
    AdvertisingState& adState;
    PeerMatcher& matcher;
    logi::flow::cli::PersistedPeerState& peerState;
    const bool& outboundSessionActive;
    const std::string& peerAddress;  // CLI --peer
    const std::string& removeGuardFile;
    std::string& pendingOutboundPeer;       // output: address queued
    bool& queuedSavedPeerOutbound;          // output: true after first
                                            //         saved-peer queue
    std::int64_t& lastSavedPeerOutboundMs;  // output: updated on queue
    std::ostream& out;
    logi::flow::cli::Clock::time_point daemonStart;

    // Decide whether to queue a TCP outbound handshake to the
    // saved peer after seeing a beacon/ping/discovery from
    // `address`.  No-op if the queue is busy, the saved peer
    // doesn't match, or the debounce window hasn't elapsed.
    void queueSavedPeerOutbound(const std::string& address, const std::optional<std::uint32_t>& channel,
                                const std::string& hostName, const char* source);

    // Decide whether to queue a pairing-cycle outbound
    // handshake.  Honors the post-remove grace windows in
    // adState.  No-op if a queue is already pending, if we
    // have a valid saved peer, etc.
    void queuePairingOutbound(const std::string& address, const char* source);
};

}  // namespace logi::flow::cli
