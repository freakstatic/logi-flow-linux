#pragma once

#include "logi/flow/cli/CliTypes.hpp"

#include <cstdint>
#include <iosfwd>
#include <optional>
#include <string>
#include <vector>

namespace logi::flow::cli {

struct HidSwitchResult {
    bool ok = false;
    std::string message;
};
struct HidRawDeviceInfo {
    std::string path;
    std::string sysfsName;
    std::string hidName;
    std::string driver;
    std::string uniq;
    std::uint16_t vendorId = 0;
    std::uint16_t productId = 0;
    bool isLogitech = false;
    bool hasInputKeys = false;
    bool hasRelativeAxes = false;
    bool hasAbsoluteAxes = false;
};
struct HidppFeatureProbe {
    bool supported = false;
    std::uint8_t requestedDeviceIndex = 0;
    std::uint8_t responseDeviceIndex = 0;
    std::uint8_t featureIndex = 0;
    std::uint8_t featureType = 0;
    std::uint8_t featureVersion = 0;
    Bytes response;
    std::string diagnostic;
};
struct HidppHostInfo {
    bool valid = false;
    int numHosts = 0;
    std::optional<int> currentHost;
    int flags = 0;
    Bytes response;
    std::string diagnostic;
};
struct HidppSwitchTarget {
    HidRawDeviceInfo device;
    std::uint8_t requestedDeviceIndex = 0;
    std::uint8_t responseDeviceIndex = 0;
    std::uint8_t changeHostFeatureIndex = 0;
    HidppHostInfo hostInfo;
};

// A hint for one stable, device-specific endpoint, never a cached host state.
// Discovery revalidates identity, feature routing and currentHost on every use.
// Caller owns synchronization; only kernel logitech-hidpp-device endpoints are
// eligible. Receiver-wide, unknown-driver and ambiguous discovery is not cached.
struct HidppDiscoveryCache {
    std::optional<HidppSwitchTarget> target;
};

extern const std::string kNoHidChangeHostTargetsMessage;

std::vector<HidRawDeviceInfo> enumerateHidrawDevices();
[[nodiscard]] bool looksLikeKeyboardDevice(const HidRawDeviceInfo& device);
[[nodiscard]] bool looksLikePointerDevice(const HidRawDeviceInfo& device);
std::vector<HidppSwitchTarget> discoverHidppSwitchTargets(int timeoutMs, std::ostream* err = nullptr,
                                                          const std::string& onlyPath = {},
                                                          HidppDiscoveryCache* cache = nullptr);
int commandHidList(const Args& args, std::ostream& out, std::ostream& err);
HidSwitchResult switchDiscoveredHidToHostIndex(std::uint32_t hostIndex, std::optional<int> selectedIndex, int timeoutMs,
                                               bool dryRun, std::ostream* err, const std::string& onlyPath = {},
                                               HidppDiscoveryCache* cache = nullptr);
HidSwitchResult switchDiscoveredHidToChannel(std::uint32_t channel, std::optional<int> selectedIndex, int timeoutMs,
                                             bool dryRun, std::ostream* err, const std::string& onlyPath = {});
HidSwitchResult switchAllDiscoveredHidToChannel(std::uint32_t channel, int timeoutMs, bool dryRun, std::ostream* err);
std::optional<int> inferFlowChannelFromHidDevice(const std::string& path, int timeoutMs, std::ostream* err,
                                                  std::string* message = nullptr, HidppDiscoveryCache* cache = nullptr);
std::optional<int> inferHidSwitchChannelFromDaemon(const Args& args, std::ostream& err);
int commandHidSwitch(const Args& args, std::ostream& out, std::ostream& err);

}  // namespace logi::flow::cli
