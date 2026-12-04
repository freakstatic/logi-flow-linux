#include "logi/flow/lib/ProtocolContext.hpp"

#if defined(THEKOGANS_UTIL_TYPE_Static)
#error "implementation definitions leaked into the plugin compile interface"
#endif

extern "C" bool protocol_plugin_roundtrip() {
    namespace flow = logi::flow::lib;
    const flow::Bytes key(32, 'K');
    const flow::Bytes keyId(32, 'I');
    const auto codec = flow::ProtocolContext::create({flow::defaultDeviceIdentity(), {}});
    if (!codec)
        return false;
    const auto bytes = codec.value().discoveryFrame(flow::DiscoveryKind::Initiate, {}, 1, keyId, key);
    if (!bytes)
        return false;
    const auto observation = flow::parseDiscoveryDatagram(bytes.value(), keyId, key);
    return observation && observation->flowChannel == 1;
}
