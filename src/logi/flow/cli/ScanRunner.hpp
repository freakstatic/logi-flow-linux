
#pragma once

#include "logi/flow/cli/AdvertisingState.hpp"
#include "logi/flow/cli/CliTypes.hpp"
#include "logi/flow/cli/CliPeers.hpp"   // Peer

#include <set>
#include <optional>
#include <string>
#include <vector>

namespace logi::flow::cli {

// Daemon-side UDP peer scan for the control "scan" sub-command.
// Optionally broadcasts InitiateDiscovery, then drains the UDP port
// for up to `scanMs`, decrypts each datagram, skips self addresses,
// and collects unique peers.
struct ScanRunner {
    // --- socket + crypto + state refs ---
    int udpFd;
    const Bytes& bootstrapKeyId;
    const Bytes& bootstrapKey;
    std::string& error;
    const std::set<std::string>& localIps;
    AdvertisingState& adState;
    const logi::flow::cli::Clock::time_point& daemonStart;

    // --- mutable session state ---
    std::optional<int>& localChannel;

    // --- immutable session config ---
    const std::string& broadcastAddress;
    const std::string& peerAddress;
    const bool& autoFlowChannel;

    // Run a scan for `scanMs` milliseconds.  When `active` is true,
    // broadcasts 3 InitiateDiscovery packets first to seed the
    // network.  Returns the deduplicated list of peers seen.
    std::vector<logi::flow::cli::Peer> scan(int scanMs, bool active);
};

}  // namespace logi::flow::cli
