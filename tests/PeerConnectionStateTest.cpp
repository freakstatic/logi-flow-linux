#include "logi/flow/cli/OutboundQueue.hpp"

#include <iostream>
#include <sstream>
#include <stdexcept>

namespace {
namespace cli = logi::flow::cli;

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

void sharedPolicyAndQueue() {
    cli::PersistedPeerState peer;
    peer.valid = peer.confirmed = true;
    peer.peerAddress = "192.0.2.1";
    peer.peerHostName = "fixture";
    peer.peerChannel = 0;
    cli::PeerConnectionState connection;
    cli::PeerMatcher matcher{peer, connection};
    cli::AdvertisingState advertising;
    bool active = false;
    const std::string requested, guard;
    std::ostringstream output;
    cli::OutboundQueue queue{advertising, matcher,    peer,   active,           requested,
                             guard,       connection, output, cli::Clock::now()};
    require(connection.lastSavedPeerOutboundMs == -30000, "initial saved-peer backdate changed");
    for (int flags = 0; flags < 8; ++flags) {
        connection.reconnectEnabled = flags & 1;
        connection.savedPeerPresenceEnabled = flags & 2;
        connection.savedPeerReconnectEnabled = flags & 4;
        require(matcher.discoveryLooksLikeSavedPeer(peer.peerAddress, 0) == connection.reconnectEnabled &&
                    matcher.presenceLooksLikeSavedPeer(peer.peerAddress, 0) == connection.savedPeerPresenceEnabled &&
                    matcher.reconnectLooksLikeSavedPeer(peer.peerAddress, 0) == connection.savedPeerReconnectEnabled,
                "matching conflated independent connection gates or copied stale values");
    }
    require(matcher.savedPeerMatchesDiscovery("192.0.2.2", 1, "fixture") &&
                !matcher.savedPeerMatchesDiscovery("192.0.2.2", 2, "fixture"),
            "saved-peer one-based discovery tolerance changed");
    queue.queueSavedPeerOutbound(peer.peerAddress, 0, peer.peerHostName, "test");
    require(connection.pendingOutboundPeer == peer.peerAddress && connection.queuedSavedPeerOutbound,
            "outbound work was not visible through the shared owner");
    queue.queueSavedPeerOutbound("192.0.2.2", 0, peer.peerHostName, "test");
    require(connection.pendingOutboundPeer == peer.peerAddress, "single pending slot was overwritten");
    connection.pendingOutboundPeer.clear();
    connection.queuedSavedPeerOutbound = false;
    connection.lastSavedPeerOutboundMs = 0;
    queue.queueSavedPeerOutbound(peer.peerAddress, 0, peer.peerHostName, "test");
    require(connection.pendingOutboundPeer.empty(), "saved-peer debounce was bypassed");
    connection.lastSavedPeerOutboundMs = -30000;
    active = true;
    queue.queueSavedPeerOutbound(peer.peerAddress, 0, peer.peerHostName, "test");
    require(connection.pendingOutboundPeer.empty(), "active session queued a second outbound attempt");
    active = false;
    connection.savedPeerReconnectEnabled = false;
    queue.queueSavedPeerOutbound(peer.peerAddress, 0, peer.peerHostName, "test");
    require(connection.pendingOutboundPeer.empty(), "updated reconnect gate was not observed");

    peer = {};
    advertising.untilMs = cli::AdvertisingState::kForever;
    advertising.pairAdvertise = true;
    queue.queuePairingOutbound("192.0.2.3", "beacon");
    require(connection.pendingOutboundPeer == "192.0.2.3" && advertising.pairOutboundAttempted,
            "pairing no longer shares the single outbound slot");
    connection.pendingOutboundPeer.clear();
    queue.queuePairingOutbound("192.0.2.4", "beacon");
    require(connection.pendingOutboundPeer.empty(), "pairing attempt guard was lost");
}
}  // namespace

int main() {
    try {
        sharedPolicyAndQueue();
    } catch (const std::exception& error) {
        std::cerr << "Peer connection state test failed: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
