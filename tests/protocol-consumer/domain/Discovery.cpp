#include "logi/flow/lib/protocol/Discovery.hpp"

bool discoveryDomain() {
    namespace w = logi::flow::lib;
    const w::Bytes id(32, 'i'), key(32, 'k');
    const auto frame = w::makeDiscoveryFrame(2, id, key);
    const auto observation = w::parseDiscoveryDatagram(frame, id, key);
    return observation && observation->flowChannel == 2 && observation->packetClass == "InitiateDiscoveryPacket" &&
           w::kDiscoveryReplyPeerDiscoveryPad == 20 && w::kBeaconTailDirected == "e9df";
}
