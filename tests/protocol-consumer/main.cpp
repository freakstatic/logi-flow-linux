#include "logi/flow/lib/protocol/ProtocolContext.hpp"

#include <cstdlib>
#include <iostream>
#include <string>

int main() {
    using namespace logi::flow::lib;

    const Bytes key(32, 'K');
    const Bytes keyId(32, 'I');
    const auto codec = ProtocolContext::create({defaultDeviceIdentity(), {}});
    if (!codec) {
        std::cerr << "ProtocolContext creation failed: " << codec.error().message() << '\n';
        return EXIT_FAILURE;
    }
    const auto frame = codec.value().discoveryFrame(DiscoveryKind::Initiate, {}, 2, keyId, key, 0, 0);
    if (!frame) {
        std::cerr << "public discovery builder failed: " << frame.error().message() << '\n';
        return EXIT_FAILURE;
    }

    const auto observation = parseDiscoveryDatagram(frame.value(), keyId, key);
    if (!observation || observation->keyId != keyId || observation->packetClass != "InitiateDiscoveryPacket" ||
        observation->flowChannel != 2) {
        std::cerr << "public discovery parser did not recover the encoded packet fields\n";
        return EXIT_FAILURE;
    }

    return EXIT_SUCCESS;
}
