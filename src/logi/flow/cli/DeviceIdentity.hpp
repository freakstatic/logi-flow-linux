#pragma once

#include "logi/flow/cli/DaemonSettings.hpp"

#include <optional>
#include <vector>

namespace logi::flow::cli {

/// Match a configured device by stable identity when both sides have one;
/// otherwise use the stored hidraw path as a compatibility fallback.
[[nodiscard]] bool configuredDeviceMatches(const ConfiguredFlowDevice& configured, const HidRawDeviceInfo& device);

/// Resolve the best present interface for a saved device. A uniq match wins
/// over a path match so hidraw numbering changes do not redirect the setting;
/// a conflicting non-empty uniq will not be overridden by a reused path.
[[nodiscard]] std::optional<HidRawDeviceInfo> resolveConfiguredDevice(const ConfiguredFlowDevice& configured,
                                                                      const std::vector<HidRawDeviceInfo>& devices);

}  // namespace logi::flow::cli
