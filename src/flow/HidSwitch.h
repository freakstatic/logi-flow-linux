#pragma once

#include "flow/CliCommon.h"
#include "flow/MarconiCrypto.h"

#include <cstdint>
#include <iosfwd>
#include <optional>
#include <string>
#include <vector>

namespace logi::flow::cli {

struct HidSwitchResult { bool ok = false; std::string message; };
struct HidRawDeviceInfo {
    std::string path, sysfsName, hidName, driver, uniq;
    std::uint16_t vendorId = 0, productId = 0;
    bool isLogitech = false;
};
struct HidppFeatureProbe {
    bool supported = false;
    std::uint8_t requestedDeviceIndex = 0, responseDeviceIndex = 0, featureIndex = 0, featureType = 0, featureVersion = 0;
    Bytes response;
};
struct HidppHostInfo { bool valid = false; int numHosts = 0, currentHost = -1, flags = 0; Bytes response; };
struct HidppSwitchTarget {
    HidRawDeviceInfo device;
    std::uint8_t requestedDeviceIndex = 0, responseDeviceIndex = 0, changeHostFeatureIndex = 0;
    HidppHostInfo hostInfo;
};

extern const std::string kNoHidChangeHostTargetsMessage;

std::vector<HidRawDeviceInfo> enumerateHidrawDevices();
std::vector<HidppSwitchTarget> discoverHidppSwitchTargets(int timeoutMs, std::ostream *err = nullptr, const std::string &onlyPath = {});
int commandHidList(const Args &args, std::ostream &out, std::ostream &err);
HidSwitchResult switchDiscoveredHidToHostIndex(std::uint32_t hostIndex, std::optional<int> selectedIndex, int timeoutMs, bool dryRun, std::ostream *err, const std::string &onlyPath = {});
HidSwitchResult switchDiscoveredHidToChannel(std::uint32_t channel, std::optional<int> selectedIndex, int timeoutMs, bool dryRun, std::ostream *err, const std::string &onlyPath = {});
HidSwitchResult switchAllDiscoveredHidToChannel(std::uint32_t channel, int timeoutMs, bool dryRun, std::ostream *err);
std::optional<int> inferFlowChannelFromHidDevice(const std::string &path, int timeoutMs, std::ostream *err, std::string *message = nullptr);
std::optional<int> inferHidSwitchChannelFromDaemon(const Args &args, std::ostream &err);
int commandHidSwitch(const Args &args, std::ostream &out, std::ostream &err);

} // namespace logi::flow::cli
