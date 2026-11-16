
#pragma once

#include "logi/flow/cli/AdvertisingState.hpp"
#include "logi/flow/cli/CliTypes.hpp"
#include "logi/flow/cli/UdpSender.hpp"
#include "logi/flow/cli/PeerConnectionState.hpp"

#include <string>

namespace logi::flow::cli {

// Broadcasts Flow presence to the saved peer, the explicit-advertise
// peer, and the broadcast address while the advertising window is
// active.  Cheap to construct (just refs); one instance per loop
// scope that wants to call it.
struct PresenceBroadcaster {
    AdvertisingState& adState;
    const logi::flow::cli::Clock::time_point& daemonStart;
    UdpSender& udp;
    const std::string& peerAddress;
    const PeerConnectionState& connection;
    const std::string& broadcastAddress;

    // Send the presence triplet to peerAddress (if non-empty),
    // advertisePeerAddress (if non-empty), and broadcastAddress.
    // No-op if the advertising window is closed.
    void broadcast() const;
};

}  // namespace logi::flow::cli
