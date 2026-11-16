#pragma once

#include <cstdint>
#include <string>

namespace logi::flow::cli {

// Daemon-lifetime reconnect/advertising coordination, not protocol readiness.
// One instance is shared by discovery, control and both session directions.
// Keep the three gates distinct: observed native sequencing changes them at
// different points. Pending outbound work is a single slot, not a retry queue.
struct PeerConnectionState {
    bool reconnectEnabled = false;
    bool savedPeerPresenceEnabled = false;
    bool savedPeerReconnectEnabled = false;
    std::string advertisePeerAddress{};
    std::string pendingOutboundPeer{};
    bool queuedSavedPeerOutbound = false;
    bool postRemovePairingSessionActive = false;
    std::int64_t lastSavedPeerOutboundMs = -30000;
};

}  // namespace logi::flow::cli
