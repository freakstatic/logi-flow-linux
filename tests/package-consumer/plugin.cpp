#include "logi/flow/lib/FlowProtocol.hpp"

#if defined(THEKOGANS_UTIL_TYPE_Static)
#error "implementation definitions leaked into the plugin compile interface"
#endif

extern "C" bool protocol_plugin_roundtrip() {
    namespace flow = logi::flow::lib;
    const flow::Bytes key(32, 'K');
    const flow::Bytes keyId(32, 'I');
    const auto bytes = flow::makeDiscoveryFrame(1, keyId, key);
    const auto observation = flow::parseDiscoveryDatagram(bytes, keyId, key);
    return observation && observation->flowChannel == 1;
}
