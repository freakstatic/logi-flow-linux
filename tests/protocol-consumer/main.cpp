#include "logi/flow/lib/protocol/FlowProtocol.hpp"

#include <cstdlib>
#include <iostream>
#include <string>

int main() {
    using namespace logi::flow::lib;

    const Bytes key(32, 'K');
    const Bytes keyId(32, 'I');
    std::string error;
    const Bytes frame = makeDiscoveryFrame(2, keyId, key, &error, 0, 0);
    if (frame.empty()) {
        std::cerr << "public discovery builder failed: " << error << '\n';
        return EXIT_FAILURE;
    }

    const auto observation = parseDiscoveryDatagram(frame, keyId, key);
    if (!observation || observation->keyId != keyId || observation->packetClass != "InitiateDiscoveryPacket" ||
        observation->flowChannel != 2) {
        std::cerr << "public discovery parser did not recover the encoded packet fields\n";
        return EXIT_FAILURE;
    }

    return EXIT_SUCCESS;
}
