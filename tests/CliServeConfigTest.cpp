// SPDX-License-Identifier: GPL-2.0-or-later

#include "logi/flow/cli/CliServeConfig.hpp"
#include "logi/flow/cli/HidSwitch.hpp"

#include "TestSupport.hpp"

#include <sstream>

namespace logi::flow::cli {
// Never touch real /dev/hidraw nodes during config parsing tests.
std::vector<HidRawDeviceInfo> enumerateHidrawDevices() {
    return {};
}
std::optional<int> inferFlowChannelFromHidDevice(const std::string&, int, std::ostream*, std::string*,
                                                 HidppDiscoveryCache*) {
    return std::nullopt;
}
}  // namespace logi::flow::cli

namespace {

using namespace logi::flow::cli;
using logi::test::require;
using logi::test::TempDir;

void testValidExplicitConfigAndBanner() {
    TempDir dir("logi-serve-cfg-");
    const std::string stateFile = dir.file("peer.state").string();

    std::ostringstream out, err;
    const Args args{"serve-peer",
                    "--bind",
                    "127.0.0.1",
                    "--peer",
                    "192.0.2.42",
                    "--broadcast",
                    "192.0.2.255",
                    "--timeout-ms",
                    "15000",
                    "--forever",
                    "--state-file",
                    stateFile,
                    "--local-hostname",
                    "linux-box",
                    "--flow-channel",
                    "2",
                    "--control-port",
                    "59901",
                    "--control-bind",
                    "127.0.0.1",
                    "--manual-advertise",
                    "--no-reconnect"};
    const auto cfg = parseServeConfig(args, out, err);
    require(cfg.has_value(), "expected valid config, got error: " + err.str());
    require(cfg->bindAddress == "127.0.0.1" && cfg->peerAddress == "192.0.2.42", "address mismatch");
    require(cfg->broadcastAddress == "192.0.2.255", "broadcast mismatch");
    require(cfg->timeoutMs == 15000 && cfg->runForever, "timeout/forever mismatch");
    require(cfg->localHostName == "linux-box" && cfg->localChannel == 2, "host/channel mismatch");
    require(cfg->controlPort == 59901 && cfg->controlBindAddress == "127.0.0.1", "control endpoint mismatch");
    require(cfg->manualAdvertise && cfg->noReconnect && !cfg->reconnectEnabled, "flag mismatch");

    const std::string banner = formatServeConfigBanner(*cfg);
    require(banner.find("linux-box") != std::string::npos, "banner missing hostname");
    require(banner.find("flowChannel=2") != std::string::npos, "banner missing flowChannel");
    require(banner.find("forever") != std::string::npos, "banner missing forever");
    require(banner.find("control=127.0.0.1:59901") != std::string::npos, "banner missing control endpoint");
    require(banner.find("manual-advertise") != std::string::npos, "banner missing manual-advertise");
}

void testInvalidFlagsRejected() {
    TempDir dir("logi-serve-cfg-bad-");
    const std::string stateFile = dir.file("peer.state").string();

    auto expectRejected = [&](Args args, std::string_view label) {
        args.push_back("--state-file");
        args.push_back(stateFile);
        std::ostringstream out, err;
        const auto parsed = parseServeConfig(args, out, err);
        require(!parsed.has_value() && !err.str().empty(), std::string("expected rejection for ") + std::string(label));
    };

    expectRejected({"serve-peer", "--flow-channel", "0", "--bind", "not-an-ip"}, "invalid --bind");
    expectRejected({"serve-peer", "--flow-channel", "0", "--peer", "bad-peer"}, "invalid --peer");
    expectRejected({"serve-peer", "--flow-channel", "0", "--broadcast", "bad-bcast"}, "invalid --broadcast");
    expectRejected({"serve-peer", "--flow-channel", "0", "--timeout-ms", "0"}, "non-positive --timeout-ms");
    expectRejected({"serve-peer", "--flow-channel", "0", "--control-port", "70000"}, "out-of-range --control-port");
    expectRejected({"serve-peer", "--flow-channel", "0", "--control-port", "59900", "--control-bind", "bad-ip"},
                   "invalid --control-bind");
    expectRejected({"serve-peer", "--flow-channel", "256"}, "out-of-range --flow-channel");
    expectRejected({"serve-peer", "--flow-channel", "-1"}, "negative --flow-channel");
    expectRejected({"serve-peer", "--flow-channel", "auto"}, "unresolvable auto channel without HID device");
}

}  // namespace

int main() {
    return logi::test::runTestSuite("CliServeConfigTest", [] {
        testValidExplicitConfigAndBanner();
        testInvalidFlagsRejected();
    });
}
