#pragma once

#include "logi/flow/cli/DeviceIdentity.hpp"

#include <cstddef>
#include <optional>
#include <vector>

namespace logi::flow::cli {

enum class SetupDeviceRole {
    Mouse,
    Keyboard,
    Unknown
};

[[nodiscard]] std::optional<SetupDeviceRole> inferSetupDeviceRole(const HidRawDeviceInfo& device);
[[nodiscard]] std::vector<std::size_t> setupDeviceIndices(const std::vector<HidRawDeviceInfo>& devices,
                                                          SetupDeviceRole role);
[[nodiscard]] std::optional<std::size_t> configuredSetupDeviceIndex(
    const std::vector<HidRawDeviceInfo>& devices, const std::vector<std::size_t>& roleIndices,
    const std::optional<ConfiguredFlowDevice>& configured);
[[nodiscard]] std::optional<std::size_t> setupDeviceIndex(int roleIndex, const std::vector<HidRawDeviceInfo>& devices,
                                                          const std::vector<std::size_t>& roleIndices,
                                                          SetupDeviceRole expectedRole);

}  // namespace logi::flow::cli
