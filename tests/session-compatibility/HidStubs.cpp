#include "logi/flow/cli/HidSwitch.hpp"

#include <cstdlib>
#include <fstream>

namespace logi::flow::cli {

const std::string kNoHidChangeHostTargetsMessage = "test peer: hardware access disabled";

std::vector<HidRawDeviceInfo> enumerateHidrawDevices() {
    return {};
}
std::vector<HidppSwitchTarget> discoverHidppSwitchTargets(int, std::ostream*, const std::string&,
                                                          HidppDiscoveryCache*) {
    return {};
}
std::optional<int> inferFlowChannelFromHidDevice(const std::string&, int, std::ostream*, std::string*,
                                                 HidppDiscoveryCache*) {
    // Test-only physical mouse observation, not an owner control command. No
    // production environment hook or real hidraw access is compiled into tests.
    if (const auto* root = std::getenv("LOGI_FLOW_TEST_IO_DIR")) {
        std::ifstream input(std::string(root) + "/owner-host");
        int host = -1;
        if (input >> host && host >= 0 && host <= 3)
            return host;
    }
    return std::nullopt;
}
std::optional<int> inferHidSwitchChannelFromDaemon(const Args&, std::ostream&) {
    return std::nullopt;
}
HidSwitchResult switchDiscoveredHidToHostIndex(std::uint32_t target, std::optional<int>, int, bool dryRun,
                                               std::ostream*, const std::string& path, HidppDiscoveryCache*) {
    if (!dryRun)
        if (const auto* root = std::getenv("LOGI_FLOW_TEST_IO_DIR"))
            std::ofstream(std::string(root) + "/hid-switches", std::ios::app) << path << ':' << target << '\n';
    return {false, kNoHidChangeHostTargetsMessage};
}
HidSwitchResult switchDiscoveredHidToChannel(std::uint32_t, std::optional<int>, int, bool, std::ostream*,
                                             const std::string&) {
    return {false, kNoHidChangeHostTargetsMessage};
}
HidSwitchResult switchAllDiscoveredHidToChannel(std::uint32_t, int, bool, std::ostream*) {
    return {false, kNoHidChangeHostTargetsMessage};
}
int commandHidList(const Args&, std::ostream&, std::ostream&) {
    return 1;
}
int commandHidSwitch(const Args&, std::ostream&, std::ostream&) {
    return 1;
}

}  // namespace logi::flow::cli
