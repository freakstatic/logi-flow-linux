#include "logi/flow/lib/protocol/DevicePackets.hpp"
#include "logi/flow/lib/protocol/ProtocolContext.hpp"

bool deviceDomain() {
    namespace w = logi::flow::lib;
    const auto codec = w::ProtocolContext::create({w::defaultDeviceIdentity(), {}});
    if (!codec)
        return false;
    const auto body = codec.value().deviceConnectBody(true, "fixture", 0);
    if (!body)
        return false;
    const auto packet = w::parseFarsPacketResult(body.value());
    if (!packet)
        return false;
    const auto parsed = codec.value().deviceConnect(packet.value().payload);
    return parsed && parsed.value().hostName == "fixture" && parsed.value().channel == 0;
}
