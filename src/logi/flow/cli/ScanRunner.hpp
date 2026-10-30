
#pragma once

#include "logi/flow/cli/AdvertisingState.hpp"
#include "logi/flow/cli/CliTypes.hpp"
#include "logi/flow/cli/CliPeers.hpp"   // Peer
#include "logi/flow/cli/ControlReply.hpp"
#include "logi/flow/cli/SocketUtil.hpp"
#include "logi/flow/lib/protocol/FlowProtocol.hpp"

#include <memory>
#include <set>
#include <string>
#include <vector>

namespace logi::flow::cli {

// Deadline-driven control scans. DiscoveryProcessor remains the sole UDP reader;
// scans observe its decoded datagrams without waiting or competing for the fd.
struct ScanRunner {
    // --- socket + crypto + state refs ---
    const Bytes& bootstrapKeyId;
    const Bytes& bootstrapKey;
    std::string& error;
    const std::set<std::string>& localIps;
    AdvertisingState& adState;
    const logi::flow::cli::Clock::time_point& daemonStart;

    // --- mutable session state ---
    const int& localChannel;

    // --- immutable session config ---
    const std::string& broadcastAddress;
    const std::string& peerAddress;

    PendingControlReply begin(int scanMs, bool active, bool debug, Clock::time_point now = Clock::now());
    void observe(const UdpDatagram& datagram, std::uint16_t port, const lib::DiscoveryObservation& observation,
                 Clock::time_point now = Clock::now());

    struct Scan {
        Clock::time_point deadline;
        std::set<std::string> seen;
        std::vector<Peer> peers;
    };
    // Requests own their results. Disconnected clients release the scan naturally.
    std::vector<std::weak_ptr<Scan>> scans{};
};

}  // namespace logi::flow::cli
