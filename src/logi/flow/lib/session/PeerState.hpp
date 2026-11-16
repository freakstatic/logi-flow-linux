#pragma once

#include <cstdint>
#include <string>

namespace logi::flow::session {

// Protocol-visible pairing data. The host chooses where/how to persist it.
// valid means an endpoint/channel is known, not that pairing is confirmed.
struct PeerState {
    bool valid = false;
    bool confirmed = true;
    std::string peerAddress;
    std::string peerHostName;
    std::string localHostName;
    std::uint32_t localChannel = 0;
    std::uint32_t peerChannel = 0;
    std::uint32_t settingsCounter = 0;
    bool enabled = true;
    // Host-owned persistent identifier, never serialized onto the Flow wire.
    std::string peerId;
};

}  // namespace logi::flow::session
