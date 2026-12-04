#include "logi/flow/cli/HidSwitch.hpp"
#include "logi/flow/cli/HidppIo.hpp"
#include "logi/flow/cli/SocketUtil.hpp"

#include <unistd.h>

#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>

namespace {
namespace cli = logi::flow::cli;
struct Route {
    std::uint8_t responseIndex;
    std::uint8_t feature;
};
struct Request {
    std::uint8_t device;
    std::uint8_t feature;
};
std::vector<cli::HidRawDeviceInfo> devices;
std::map<std::uint8_t, Route> routes;
std::vector<Request> requests;
int simulatedTimeoutMs = 0;
int host = 0;
int opens = 0;
bool openFails = false;
bool hostReplies = true;

void require(bool value, const char* message) {
    if (!value)
        throw std::runtime_error(message);
}

void reset() {
    cli::HidRawDeviceInfo device;
    device.path = "/fixture/keyboard";
    device.sysfsName = "fixture-hidraw";
    device.hidName = "Logitech fixture keyboard";
    device.driver = "logitech-hidpp-device";
    device.uniq = "fixture-serial";
    device.vendorId = 0x046d;
    device.productId = 1;
    device.isLogitech = true;
    devices = {device};
    routes = {{2, {2, 9}}};
    requests.clear();
    simulatedTimeoutMs = 0;
    opens = 0;
    host = 0;
    openFails = false;
    hostReplies = true;
}

std::vector<cli::HidppSwitchTarget> discover(cli::HidppDiscoveryCache& cache, std::ostream* log = nullptr) {
    requests.clear();
    simulatedTimeoutMs = 0;
    return cli::discoverHidppSwitchTargets(150, log, "/fixture/keyboard", &cache);
}
}  // namespace

namespace logi::flow::cli {
// No enumeration/open/ioctl/write on real host HID devices is linked into this
// executable. Descriptors are anonymous pipes; exchanges are deterministic data.
std::vector<HidRawDeviceInfo> enumerateHidrawDevices() {
    return devices;
}
UniqueFd openHidraw(const std::string& path, std::ostream*) {
    require(path == "/fixture/keyboard", "unexpected path opened");
    ++opens;
    if (openFails)
        return {};
    int fds[2];
    require(pipe(fds) == 0, "fixture pipe failed");
    close(fds[1]);
    return UniqueFd(fds[0]);
}
std::string HidppIoResult::diagnostic() const {
    return status == HidppIoStatus::Reply ? "reply" : "no-reply-unconfirmed";
}
HidppIoResult exchangeHidpp(int fd, std::uint8_t device, std::uint8_t feature, std::uint8_t function,
                            const lib::Bytes& params, int timeoutMs) {
    require(fd >= 0 && function == 0, "discovery attempted a ChangeHost write");
    requests.push_back({device, feature});
    if (feature == 0) {
        require(params == Bytes("\x18\x14", 2), "wrong feature discovery request");
        if (auto it = routes.find(device); it != routes.end()) {
            Bytes reply(20, '\0');
            reply[0] = '\x11';
            reply[1] = static_cast<char>(it->second.responseIndex);
            reply[3] = '\x08';
            reply[4] = static_cast<char>(it->second.feature);
            return {HidppIoStatus::Reply, reply};
        }
    } else {
        require(params.empty(), "current-host query unexpectedly has parameters");
        bool routed = false;
        for (const auto& [index, route] : routes)
            routed |= route.responseIndex == device && route.feature == feature;
        require(routed, "queried a stale feature or device index");
        if (hostReplies) {
            Bytes reply(20, '\0');
            reply[0] = '\x11';
            reply[1] = static_cast<char>(device);
            reply[2] = static_cast<char>(feature);
            reply[3] = '\x08';
            reply[4] = 3;
            reply[5] = static_cast<char>(host);
            return {HidppIoStatus::Reply, reply};
        }
    }
    simulatedTimeoutMs += timeoutMs;
    return {};
}
}  // namespace logi::flow::cli

int main() {
    try {
        reset();
        cli::HidppDiscoveryCache cache;
        std::ostringstream log;
        auto targets = discover(cache, &log);
        require(targets.size() == 1 && cache.target && requests.size() == 5 && simulatedTimeoutMs == 450,
                "cold discovery changed exhaustive probing or failed to cache the unique device");
        host = 1;
        targets = discover(cache, &log);
        require(targets.size() == 1 && requests.size() == 2 && simulatedTimeoutMs == 0 && requests[0].device == 2 &&
                    requests[0].feature == 0 && requests[1].feature == 9,
                "warm discovery still waits on unused device indexes or skips validation");
        require(targets[0].hostInfo.currentHost == 1 && cache.target->hostInfo.currentHost == 1,
                "currentHost was reused instead of freshly queried");
        require(log.str().find("stage=target-cache result=validated") != std::string::npos,
                "validated fast path is not diagnosable");

        // Firmware/routing changes force complete rediscovery, not stale-feature I/O.
        routes[2].feature = 11;
        targets = discover(cache, &log);
        require(targets.size() == 1 && targets[0].changeHostFeatureIndex == 11 && requests.size() == 6 && cache.target,
                "changed feature index did not invalidate and rediscover");
        routes[2].responseIndex = 3;
        targets = discover(cache);
        require(targets.size() == 1 && targets[0].responseDeviceIndex == 3 && requests.size() == 6,
                "changed response device index did not trigger exhaustive rediscovery");
        routes = {{3, {3, 12}}};
        targets = discover(cache);
        require(targets.size() == 1 && targets[0].responseDeviceIndex == 3 && requests.size() == 6,
                "changed device index did not trigger exhaustive rediscovery");
        targets = discover(cache);
        require(requests.size() == 2 && requests[0].device == 3 && requests[1].feature == 12,
                "rediscovered route was not used on the next request");

        // A reused /dev/hidrawN is not the cached physical endpoint.
        devices[0].uniq = "replacement-serial";
        targets = discover(cache);
        require(requests.size() == 5 && cache.target->device.uniq == "replacement-serial",
                "replacement identity reused the old route hint");
        devices[0].productId = 2;
        discover(cache);
        require(requests.size() == 5, "changed product identity reused a cached route");
        devices[0].driver = "replacement-driver";
        discover(cache);
        require(requests.size() == 5 && !cache.target, "unknown driver reused or stored a cached route");
        devices[0].path = "/fixture/other";
        const auto previousOpens = opens;
        require(discover(cache).empty() && !cache.target && opens == previousOpens,
                "missing path opened another device or retained the old hint");

        reset();
        discover(cache);
        openFails = true;
        require(discover(cache).empty() && !cache.target, "open failure retained a cache entry");
        openFails = false;
        discover(cache);
        hostReplies = false;
        targets = discover(cache);
        require(targets.size() == 1 && !targets[0].hostInfo.currentHost && !cache.target,
                "missing host reply reused stale ownership or cached an unvalidated route");
        hostReplies = true;
        discover(cache);
        host = 255;
        targets = discover(cache);
        require(!targets[0].hostInfo.currentHost && !cache.target, "invalid host was accepted from cache");
        host = 0;
        discover(cache);
        routes.clear();
        require(discover(cache).empty() && !cache.target, "offline device retained a usable route");

        reset();
        routes = {{1, {1, 8}}, {2, {2, 9}}};
        require(discover(cache).size() == 2 && !cache.target && requests.size() == 6,
                "ambiguous discovery was collapsed to a cached single target");
        discover(cache);
        require(requests.size() == 6 && !cache.target, "ambiguous discovery was cached on reuse");

        reset();
        devices[0].hidName = "Logitech Receiver";
        require(discover(cache).size() == 1 && requests.size() == 8 && !cache.target,
                "receiver-wide routing was incorrectly cached");
        reset();
        devices[0].uniq.clear();
        require(discover(cache).size() == 1 && !cache.target, "unstable identity was cached");
        discover(cache);
        require(requests.size() == 5 && !cache.target, "unstable identity used the warm path");

        reset();
        discover(cache);
        requests.clear();
        require(cli::discoverHidppSwitchTargets(150, nullptr, {}, &cache).size() == 1 && requests.size() == 8 &&
                    !cache.target,
                "unscoped inventory used a single-endpoint cache");
        requests.clear();
        require(cli::discoverHidppSwitchTargets(150, nullptr, "/fixture/keyboard").size() == 1 && requests.size() == 5,
                "uncached CLI discovery behavior changed");

        reset();
        routes = {{255, {2, 9}}, {2, {2, 9}}};
        require(discover(cache).size() == 1 && requests.size() == 5 && cache.target,
                "aliases for the same route were counted as multiple targets");
        discover(cache);
        require(requests.size() == 2 && requests[0].device == 255 && requests[1].device == 2,
                "cached requested/response device index mapping was lost");

        std::cout << "HID discovery: cold 5 exchanges/450 ms simulated timeout; warm 2 exchanges/0 ms timeout\n";
    } catch (const std::exception& error) {
        std::cerr << "HID discovery regression: " << error.what() << '\n';
        return 1;
    }
}
