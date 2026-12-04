#pragma once

#include "logi/flow/cli/DaemonSettings.hpp"

#include <optional>
#include <vector>

namespace logi::flow::cli {

[[nodiscard]] bool configuredDeviceMatches(const ConfiguredFlowDevice& configured, const HidRawDeviceInfo& device);

[[nodiscard]] std::optional<HidRawDeviceInfo> resolveConfiguredDevice(const ConfiguredFlowDevice& configured,
                                                                      const std::vector<HidRawDeviceInfo>& devices);

}
