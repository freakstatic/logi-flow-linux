
#pragma once

#include "logi/flow/cli/AdvertisingState.hpp"
#include "logi/flow/cli/CliTypes.hpp"
#include "logi/flow/cli/OutboundQueue.hpp"
#include "logi/flow/cli/PeerMatcher.hpp"
#include "logi/flow/cli/UdpSender.hpp"
#include "logi/flow/cli/SocketUtil.hpp"

#include <cstdint>
#include <functional>
#include <iosfwd>
#include <string>

namespace logi::flow::cli {

// UDP discovery datagram processor.  Drains both UDP discovery ports
// (59870 broadcast + 59871 directed), decrypts each datagram with the
// bootstrap key, classifies it (InitiateDiscovery / Beacon / Ping),
// and performs the corresponding daemon action.
struct DiscoveryProcessor {
    // --- socket FDs (read at method time) ---
    int udpFd;
    int udpPeerFd;

    // --- crypto + state refs ---
    const Bytes& bootstrapKeyId;
    const Bytes& bootstrapKey;
    const std::set<std::string>& localIps;
    AdvertisingState& adState;
    PeerMatcher& matcher;
    logi::flow::cli::PersistedPeerState& peerState;
    UdpSender& udp;
    OutboundQueue& outQueue;
    const logi::flow::cli::Clock::time_point& daemonStart;

    // --- mutable session state ---
    std::string& pendingOutboundPeer;

    // --- immutable session config ---
    const std::string& peerAddress;
    const std::string& advertisePeerAddress;
    const bool& reconnectEnabled;

    // --- output stream ---
    std::ostream& out;

    // --- callbacks supplied by the daemon runtime ---
    std::function<bool(const logi::flow::cli::PersistedPeerState&)> saveKnownPeerState;
    std::function<bool(const std::string&, const std::optional<std::uint32_t>&, const std::string&, const char*)>
        refreshPeerAddressFromDiscovery;
    std::function<bool(const std::string&, const std::optional<std::uint32_t>&, const std::string&)>
        shouldAnswerInitiateDiscovery;
    std::function<bool(const std::string&, const std::optional<std::uint32_t>&, const std::string&)> shouldAnswerBeacon;
    std::function<void(const UdpDatagram&, std::uint16_t, const lib::DiscoveryObservation&)> observed{};

    // Main entry point.  Drains both UDP ports, decrypts each
    // datagram, classifies, and dispatches the appropriate response.
    // No-op on both ports if neither FD is open.
    void drain();
};

}  // namespace logi::flow::cli
