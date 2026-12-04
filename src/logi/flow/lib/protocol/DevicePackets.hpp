#pragma once

#include "logi/flow/lib/protocol/Packets.hpp"

namespace logi::flow::lib {

enum class DevicePacketProfile {
    Connect,
    Settings,
    InitiateForward,
    InitiateReverse,
    SetCurrentHost
};

struct DeviceConnectInfo {
    std::uint32_t channel = 0;
    std::string hostName;
};

}
