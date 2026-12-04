#include "logi/flow/lib/protocol/Discovery.hpp"

#include "logi/flow/lib/protocol/ProtocolContext.hpp"

bool discoveryDomain() {
    namespace w = logi::flow::lib;
    const w::Bytes id(32, 'i'), key(32, 'k');
    const auto codec = w::ProtocolContext::create({w::defaultDeviceIdentity(), {}});
    if (!codec)
        return false;
    const auto frame = codec.value().discoveryFrame(w::DiscoveryKind::Initiate, {}, 2, id, key);
    if (!frame)
        return false;
    const auto observation = w::parseDiscoveryDatagram(frame.value(), id, key);
    return observation && observation->flowChannel == 2 && observation->packetClass == "InitiateDiscoveryPacket" &&
           w::kDiscoveryReplyPeerDiscoveryPad == 20 && w::kBeaconTailDirected == "e9df";
}
