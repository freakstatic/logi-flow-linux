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

[[nodiscard]] Bytes makeDeviceConnectBody(const char* packetClass, const std::string& hostName, std::uint32_t channel);
[[nodiscard]] Bytes makeClientDeviceConnectBody(const std::string& hostName, std::uint32_t channel);
[[nodiscard]] Bytes makeServerDeviceConnectBody(const std::string& hostName, std::uint32_t channel);
[[nodiscard]] std::optional<DeviceConnectInfo> parseDeviceConnectPayload(const Bytes& payload);

}  // namespace logi::flow::lib
