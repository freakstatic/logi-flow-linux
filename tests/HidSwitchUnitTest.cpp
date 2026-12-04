// SPDX-License-Identifier: GPL-2.0-or-later

#include "logi/flow/cli/HidSwitch.hpp"

#include "TestSupport.hpp"

#include <sstream>

namespace {

using namespace logi::flow::cli;
using logi::test::require;

void testCommandHidSwitchArgumentValidation() {
    {
        std::ostringstream out, err;
        require(commandHidSwitch({"hid-switch", "--channel", "0"}, out, err) == 2,
                "invalid 1-based --channel 0 should fail with exit 2");
        require(err.str().find("--channel") != std::string::npos, "expected --channel error message");
    }
    {
        std::ostringstream out, err;
        require(commandHidSwitch({"hid-switch", "--host-index", "256"}, out, err) == 2,
                "out-of-range --host-index should fail with exit 2");
    }
    {
        std::ostringstream out, err;
        require(commandHidSwitch({"hid-switch", "--host-index", "1", "--path", "/dev/hidraw-nonexistent-test",
                                  "--device-idx", "256", "--feature-idx", "1", "--dry-run"},
                                 out, err) == 2,
                "out-of-range --device-idx should fail with exit 2");
    }
    {
        std::ostringstream out, err;
        require(commandHidSwitch({"hid-switch", "--host-index", "1", "--path", "/dev/hidraw-nonexistent-test",
                                  "--device-idx", "1", "--feature-idx", "0", "--dry-run"},
                                 out, err) == 2,
                "zero --feature-idx should fail with exit 2");
    }
    {
        std::ostringstream out, err;
        require(commandHidSwitch({"hid-switch", "--host-index", "1", "--path", "/dev/hidraw-nonexistent-test",
                                  "--device-idx", "1", "--feature-idx", "5", "--dry-run"},
                                 out, err) == 0,
                "direct-mode --dry-run should succeed without opening hardware");
        require(out.str().find("direct=1") != std::string::npos, "direct-mode dry-run output missing direct=1");
    }
    {
        std::ostringstream out, err;
        require(commandHidSwitch({"hid-switch", "--host-index", "1", "--timeout-ms", "0", "--path",
                                  "/dev/hidraw-nonexistent-test", "--dry-run"},
                                 out, err) == 2,
                "non-positive --timeout-ms should fail with exit 2");
    }
    {
        std::ostringstream out, err;
        // Dry-run against a nonexistent explicit path must fail cleanly without touching real hardware.
        const int rc = commandHidSwitch(
            {"hid-switch", "--host-index", "1", "--path", "/dev/hidraw-nonexistent-test", "--dry-run"}, out, err);
        require(rc != 0, "nonexistent hidraw path should not succeed");
    }
}

void testCommandHidListArgumentValidation() {
    {
        std::ostringstream out, err;
        require(commandHidList({"hid-list", "--timeout-ms", "0"}, out, err) == 2,
                "non-positive --timeout-ms for hid-list should return 2");
    }
    {
        // Calling enumerateHidrawDevices must never throw even if sysfs changes or is absent.
        const auto devices = enumerateHidrawDevices();
        // Verify sorted invariant by path.
        for (std::size_t i = 1; i < devices.size(); ++i)
            require(devices[i - 1].path <= devices[i].path, "enumerateHidrawDevices output not sorted");
    }
}

void testInferChannelMissingPathFailsSafely() {
    std::ostringstream diag;
    std::string reason;
    const auto channel = inferFlowChannelFromHidDevice("/dev/hidraw-nonexistent-test", 50, &diag, &reason);
    require(!channel.has_value() && !reason.empty(), "missing device path should return nullopt with reason");
}

}  // namespace

int main() {
    return logi::test::runTestSuite("HidSwitchUnitTest", [] {
        testCommandHidSwitchArgumentValidation();
        testCommandHidListArgumentValidation();
        testInferChannelMissingPathFailsSafely();
    });
}
