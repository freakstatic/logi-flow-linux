#include "logi/flow/cli/DeviceIdentity.hpp"

namespace logi::flow::cli {

namespace {

bool matchesHardwareIds(const ConfiguredFlowDevice& configured, const HidRawDeviceInfo& device) {
    return (configured.vendorId == 0 || configured.vendorId == device.vendorId) &&
           (configured.productId == 0 || configured.productId == device.productId);
}

bool matchesStableIdentity(const ConfiguredFlowDevice& configured, const HidRawDeviceInfo& device) {
    return !configured.uniq.empty() && !device.uniq.empty() && configured.uniq == device.uniq &&
           matchesHardwareIds(configured, device);
}

}  // namespace

bool configuredDeviceMatches(const ConfiguredFlowDevice& configured, const HidRawDeviceInfo& device) {
    if (!matchesHardwareIds(configured, device))
        return false;
    if (!configured.uniq.empty() && !device.uniq.empty())
        return matchesStableIdentity(configured, device);
    return configured.path == device.path;
}

std::optional<HidRawDeviceInfo> resolveConfiguredDevice(const ConfiguredFlowDevice& configured,
                                                        const std::vector<HidRawDeviceInfo>& devices) {
    if (!configured.uniq.empty()) {
        for (const auto& device : devices) {
            if (matchesStableIdentity(configured, device))
                return device;
        }
    }

    for (const auto& device : devices) {
        if (configuredDeviceMatches(configured, device))
            return device;
    }
    return std::nullopt;
}

}  // namespace logi::flow::cli
