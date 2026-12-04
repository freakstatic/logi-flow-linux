#pragma once

#include <cstdint>
#include <string>

namespace logi::flow::cli {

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

}
