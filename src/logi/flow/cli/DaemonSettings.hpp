#pragma once

#include "logi/flow/cli/HidSwitch.hpp"

#include <cstdint>
#include <optional>
#include <string>

namespace logi::flow::cli {

struct ConfiguredFlowDevice {
    std::string path;
    std::string hidName;
    std::string uniq;
    std::uint16_t vendorId = 0;
    std::uint16_t productId = 0;
    std::optional<int> lastKnownFlowChannel;
    // Native Flow device ID, learned only with a matching stable serial or
    // supplied from independently verified metadata. Not the USB receiver PID.
    std::optional<std::uint32_t> protocolDeviceId{};
};

struct DaemonSettings {
    std::optional<ConfiguredFlowDevice> flowDevice;
    std::optional<ConfiguredFlowDevice> keyboardDevice;
};

[[nodiscard]] std::string defaultDaemonSettingsFilePath();
[[nodiscard]] DaemonSettings loadDaemonSettings(const std::string& path);
[[nodiscard]] bool saveDaemonSettings(const std::string& path, const DaemonSettings& settings);
[[nodiscard]] bool removeDaemonSettingsFile(const std::string& path);
[[nodiscard]] std::optional<HidRawDeviceInfo> resolveConfiguredFlowDevice(const DaemonSettings& settings);
[[nodiscard]] std::optional<HidRawDeviceInfo> resolveConfiguredKeyboardDevice(const DaemonSettings& settings);

}  // namespace logi::flow::cli
