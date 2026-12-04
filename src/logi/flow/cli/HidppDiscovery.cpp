#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/HidSwitch.hpp"
#include "logi/flow/cli/HidppIo.hpp"
#include "logi/flow/cli/SocketUtil.hpp"

#include <set>
#include <utility>

namespace logi::flow::cli {

// Implemented by the hidraw access layer in HidSwitch.cpp; isolated discovery
// tests replace enumeration/open/exchange without opening any host HID devices.
UniqueFd openHidraw(const std::string& path, std::ostream* err);

namespace {
constexpr std::uint8_t kHidppReportLong = 0x11;
constexpr std::uint8_t kHidppDeviceReceiver = 0xff;
constexpr std::uint16_t kHidppFeatureChangeHost = 0x1814;

HidppFeatureProbe probeHidppFeature(int fd, std::uint8_t deviceIndex, int timeoutMs) {
    HidppFeatureProbe probe;
    probe.requestedDeviceIndex = deviceIndex;
    Bytes params;
    params.push_back(static_cast<char>(kHidppFeatureChangeHost >> 8));
    params.push_back(static_cast<char>(kHidppFeatureChangeHost & 0xff));
    const auto io = exchangeHidpp(fd, deviceIndex, 0x00, 0x00, params, timeoutMs);
    probe.response = io.response;
    probe.diagnostic = io.diagnostic();
    if (probe.response.size() >= 7 && u8(probe.response[0]) == kHidppReportLong && u8(probe.response[2]) == 0x00 &&
        (u8(probe.response[3]) & 0xf0) == 0x00) {
        probe.responseDeviceIndex = u8(probe.response[1]);
        probe.featureIndex = u8(probe.response[4]);
        probe.featureType = u8(probe.response[5]);
        probe.featureVersion = u8(probe.response[6]);
        probe.supported = probe.featureIndex != 0 && probe.featureIndex != 0xff && (probe.featureType & 0x80) == 0;
    }
    return probe;
}

HidppHostInfo getHidppHostInfo(int fd, std::uint8_t deviceIndex, std::uint8_t featureIndex, int timeoutMs) {
    HidppHostInfo info;
    const auto io = exchangeHidpp(fd, deviceIndex, featureIndex, 0x00, {}, timeoutMs);
    info.response = io.response;
    info.diagnostic = io.diagnostic();
    if (info.response.size() >= 7 && u8(info.response[0]) == kHidppReportLong && u8(info.response[2]) == featureIndex &&
        (u8(info.response[3]) & 0xf0) == 0x00) {
        info.valid = true;
        info.numHosts = u8(info.response[4]);
        if (info.numHosts > 0 && u8(info.response[5]) < info.numHosts)
            info.currentHost = u8(info.response[5]);
        info.flags = u8(info.response[6]);
    }
    return info;
}

std::vector<std::uint8_t> probeIndexesFor(const HidRawDeviceInfo& device, bool scoped) {
    const bool receiver = containsCi(device.hidName, "Receiver");
    if (scoped && !receiver)
        return {kHidppDeviceReceiver, 1, 2, 3};
    std::vector<std::uint8_t> indexes;
    if (!receiver)
        indexes.push_back(kHidppDeviceReceiver);
    for (std::uint8_t i = 1; i <= 6; ++i)
        indexes.push_back(i);
    if (receiver)
        indexes.push_back(kHidppDeviceReceiver);
    return indexes;
}

bool cacheable(const HidppSwitchTarget& target, const std::string& onlyPath) {
    return !onlyPath.empty() && target.device.path == onlyPath && !target.device.uniq.empty() &&
           target.device.driver == "logitech-hidpp-device" && !containsCi(target.device.hidName, "Receiver") &&
           target.hostInfo.currentHost.has_value();
}

bool sameEndpoint(const HidRawDeviceInfo& device, const HidRawDeviceInfo& cached) {
    return device.path == cached.path && device.sysfsName == cached.sysfsName && device.uniq == cached.uniq &&
           device.vendorId == cached.vendorId && device.productId == cached.productId &&
           device.hidName == cached.hidName && device.driver == cached.driver;
}

void logHostInfo(std::ostream* err, const HidppSwitchTarget& target) {
    if (err)
        *err << "hid path=" << target.device.path
             << " stage=current-host responseDeviceIdx=" << static_cast<int>(target.responseDeviceIndex)
             << " valid=" << target.hostInfo.valid << " observedCurrentHost="
             << (target.hostInfo.currentHost ? std::to_string(*target.hostInfo.currentHost) : "unknown")
             << " result=" << target.hostInfo.diagnostic << " response=" << bytesToHex(target.hostInfo.response)
             << '\n';
}
}  // namespace

std::vector<HidppSwitchTarget> discoverHidppSwitchTargets(int timeoutMs, std::ostream* err, const std::string& onlyPath,
                                                          HidppDiscoveryCache* cache) {
    // Drop the old hint even when the device has disappeared or an open fails.
    const auto cached = cache ? std::exchange(cache->target, std::nullopt) : std::nullopt;
    std::vector<HidppSwitchTarget> targets;
    std::set<std::string> seen;
    bool foundDevice = false;
    for (const auto& device : enumerateHidrawDevices()) {
        if (!device.isLogitech || (!onlyPath.empty() && device.path != onlyPath))
            continue;
        foundDevice = true;
        UniqueFd fd = openHidraw(device.path, err);
        if (!fd)
            continue;

        if (cached && cacheable(*cached, onlyPath) && sameEndpoint(device, cached->device)) {
            const auto feature = probeHidppFeature(fd.get(), cached->requestedDeviceIndex, timeoutMs);
            if (feature.supported && feature.responseDeviceIndex == cached->responseDeviceIndex &&
                feature.featureIndex == cached->changeHostFeatureIndex) {
                auto target = *cached;
                target.device = device;
                target.hostInfo =
                    getHidppHostInfo(fd.get(), feature.responseDeviceIndex, feature.featureIndex, timeoutMs);
                if (target.hostInfo.currentHost) {
                    if (err)
                        *err << "hid path=" << device.path << " stage=target-cache result=validated\n";
                    logHostInfo(err, target);
                    cache->target = target;
                    return {target};
                }
            }
            if (err)
                *err << "hid path=" << device.path << " stage=target-cache result=invalidated\n";
        }

        for (std::uint8_t requestedIndex : probeIndexesFor(device, !onlyPath.empty())) {
            const auto changeHost = probeHidppFeature(fd.get(), requestedIndex, timeoutMs);
            if (!changeHost.supported) {
                if (err && !onlyPath.empty())
                    *err << "hid path=" << device.path
                         << " stage=feature-discovery requestedDeviceIdx=" << static_cast<int>(requestedIndex)
                         << " supported=0 result=" << changeHost.diagnostic
                         << " response=" << bytesToHex(changeHost.response) << '\n';
                continue;
            }
            const std::string key = device.path + ":" + std::to_string(changeHost.responseDeviceIndex) + ":" +
                                    std::to_string(changeHost.featureIndex);
            if (!seen.insert(key).second)
                continue;
            HidppSwitchTarget target;
            target.device = device;
            target.requestedDeviceIndex = requestedIndex;
            target.responseDeviceIndex = changeHost.responseDeviceIndex;
            target.changeHostFeatureIndex = changeHost.featureIndex;
            target.hostInfo =
                getHidppHostInfo(fd.get(), changeHost.responseDeviceIndex, changeHost.featureIndex, timeoutMs);
            if (!onlyPath.empty())
                logHostInfo(err, target);
            targets.push_back(std::move(target));
        }
    }
    if (err && !onlyPath.empty() && !foundDevice)
        *err << "hid path=" << onlyPath << " stage=device-resolution result=device-unavailable\n";
    if (cache && targets.size() == 1 && cacheable(targets.front(), onlyPath))
        cache->target = targets.front();
    return targets;
}

}  // namespace logi::flow::cli
