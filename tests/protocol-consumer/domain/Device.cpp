#include "logi/flow/lib/protocol/DevicePackets.hpp"

bool deviceDomain() {
    namespace w = logi::flow::lib;
    const auto body = w::makeServerDeviceConnectBody("fixture", 0);
    const auto packet = w::parseFarsPacketResult(body);
    if (!packet)
        return false;
    const auto parsed = w::parseDeviceConnectPayload(packet.value().payload);
    return parsed && parsed->hostName == "fixture" && parsed->channel == 0;
}
