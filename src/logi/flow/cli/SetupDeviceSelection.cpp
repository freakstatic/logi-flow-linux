#include "logi/flow/cli/SetupDeviceSelection.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/HidSwitch.hpp"

namespace logi::flow::cli {

std::optional<SetupDeviceRole> inferSetupDeviceRole(const HidRawDeviceInfo& device) {
    if (looksLikeKeyboardDevice(device))
        return SetupDeviceRole::Keyboard;
    if (looksLikePointerDevice(device))
        return SetupDeviceRole::Mouse;
    return std::nullopt;
}

std::vector<std::size_t> setupDeviceIndices(const std::vector<HidRawDeviceInfo>& devices, SetupDeviceRole role) {
    std::vector<std::size_t> indices;
    for (std::size_t i = 0; i < devices.size(); ++i) {
        if (!devices[i].isLogitech || containsCi(devices[i].hidName, "receiver"))
            continue;
        if (inferSetupDeviceRole(devices[i]) == role)
            indices.push_back(i);
    }
    return indices;
}

std::optional<std::size_t> configuredSetupDeviceIndex(const std::vector<HidRawDeviceInfo>& devices,
                                                      const std::vector<std::size_t>& roleIndices,
                                                      const std::optional<ConfiguredFlowDevice>& configured) {
    if (!configured)
        return std::nullopt;
    for (const std::size_t deviceIndex : roleIndices) {
        if (deviceIndex < devices.size() && configuredDeviceMatches(*configured, devices[deviceIndex]))
            return deviceIndex;
    }
    return std::nullopt;
}

std::optional<std::size_t> setupDeviceIndex(int roleIndex, const std::vector<HidRawDeviceInfo>& devices,
                                            const std::vector<std::size_t>& roleIndices, SetupDeviceRole expectedRole) {
    if (roleIndex < 0 || static_cast<std::size_t>(roleIndex) >= roleIndices.size())
        return std::nullopt;
    const std::size_t deviceIndex = roleIndices[static_cast<std::size_t>(roleIndex)];
    if (deviceIndex >= devices.size() || inferSetupDeviceRole(devices[deviceIndex]) != expectedRole)
        return std::nullopt;
    return deviceIndex;
}

}  // namespace logi::flow::cli
