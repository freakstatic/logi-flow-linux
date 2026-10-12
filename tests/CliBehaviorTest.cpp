#include "logi/flow/cli/CliCommandOptions.hpp"
#include "logi/flow/cli/CliControlProtocol.hpp"
#include "logi/flow/cli/CliOptionParser.hpp"
#include "logi/flow/cli/CliSetup.hpp"
#include "logi/flow/cli/DeviceIdentity.hpp"
#include "logi/flow/cli/SetupDeviceSelection.hpp"

#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace logi::flow::cli {

// The test runner injects device enumeration and channel inference. These
// stubs satisfy the command wrapper's production references without touching
// host hardware.
std::vector<HidRawDeviceInfo> enumerateHidrawDevices() {
    return {};
}

std::optional<int> inferFlowChannelFromHidDevice(const std::string&, int, std::ostream*, std::string*) {
    return std::nullopt;
}

}  // namespace logi::flow::cli

namespace {

namespace cli = logi::flow::cli;

void require(bool condition, const std::string& message) {
    if (!condition)
        throw std::runtime_error(message);
}

cli::HidRawDeviceInfo hidDevice(std::string path, std::string name, bool logitech = true) {
    cli::HidRawDeviceInfo device;
    device.path = std::move(path);
    device.hidName = std::move(name);
    device.isLogitech = logitech;
    device.vendorId = logitech ? 0x046d : 0x1234;
    return device;
}

void testOptionParsing() {
    cli::SetupOptions setup;
    std::string error;
    require(cli::parseSetupOptions({"--mouse=0", "--keyboard", "2", "--channel", "7", "--dry-run"}, &setup,
                                   &error),
            "valid setup options did not parse: " + error);
    require(setup.mouseIndex == "0" && setup.keyboardIndex == "2" && setup.channel == 7 && setup.dryRun,
            "setup options were not mapped to typed values");

    require(!cli::parseSetupOptions({"--mouse", "0", "--mouse", "1"}, &setup, &error),
            "duplicate setup option was accepted");
    require(error == "duplicate option: --mouse", "duplicate setup option error mismatch");
    require(!cli::parseSetupOptions({"--channel", "256"}, &setup, &error),
            "out-of-range setup channel was accepted");
    require(!cli::parseSetupOptions({"--keyboard", "0", "--no-link-device"}, &setup, &error),
            "conflicting keyboard setup options were accepted");
    require(!cli::parseSetupOptions({"--dry-run", "--start"}, &setup, &error),
            "dry-run and start were accepted together");
    require(cli::parseSetupOptions({"--help", "--unknown"}, &setup, &error) && setup.help,
            "setup help should take precedence over other arguments");

    cli::StatusOptions status;
    require(cli::parseStatusOptions({"--host=192.168.1.9", "--port", "59901", "--watch", "--interval-ms=500",
                                     "--raw"},
                                    &status, &error),
            "valid status options did not parse: " + error);
    require(status.host == "192.168.1.9" && status.port == 59901 && status.watch && status.raw &&
                status.intervalMs == 500,
            "status options were not mapped to typed values");
    require(!cli::parseStatusOptions({"--interval-ms", "500"}, &status, &error),
            "status interval without watch was accepted");
    require(!cli::parseStatusOptions({"--port", "65536"}, &status, &error), "out-of-range port was accepted");
    require(!cli::parseStatusOptions({"--verbose"}, &status, &error), "unknown status option was accepted");

    require(cli::parseLinkDeviceChoice(" yes ", false) == true, "yes link-device choice was not recognized");
    require(cli::parseLinkDeviceChoice("NO", true) == false, "no link-device choice was not recognized");
    require(cli::parseLinkDeviceChoice("", true) == true, "empty link-device choice did not keep its default");
    require(!cli::parseLinkDeviceChoice("maybe", false), "invalid link-device choice was accepted");

    const auto generic = cli::parseCliOptions({"--flag", "item", "--value=one"},
                                               {{"--flag", false}, {"--value", true}}, true, "test", &error);
    require(generic && generic->has("--flag") && generic->value("--value") == "one" &&
                generic->positionals == std::vector<std::string>{"item"},
            "generic CLI option parsing failed");
}

void testSetupDeviceSelectionAndIdentity() {
    auto mouse = hidDevice("/dev/hidraw0", "Logitech MX Master 3");
    mouse.uniq = "mouse-serial";
    mouse.productId = 0xb023;
    mouse.hasRelativeAxes = true;

    auto receiver = hidDevice("/dev/hidraw1", "Logitech USB Receiver");
    receiver.hasRelativeAxes = true;

    auto keyboard = hidDevice("/dev/hidraw2", "Logitech MX Keys");
    keyboard.uniq = "keyboard-serial";
    keyboard.productId = 0xb35b;
    keyboard.hasInputKeys = true;

    auto otherMouse = hidDevice("/dev/hidraw3", "Generic Mouse", false);
    otherMouse.hasRelativeAxes = true;
    const std::vector<cli::HidRawDeviceInfo> devices{mouse, receiver, keyboard, otherMouse};

    const auto mice = cli::setupDeviceIndices(devices, cli::SetupDeviceRole::Mouse);
    const auto keyboards = cli::setupDeviceIndices(devices, cli::SetupDeviceRole::Keyboard);
    require(mice == std::vector<std::size_t>{0}, "setup mouse list included a receiver or non-Logitech device");
    require(keyboards == std::vector<std::size_t>{2}, "setup keyboard list did not filter Logitech keyboards");
    require(cli::setupDeviceIndex(0, devices, mice, cli::SetupDeviceRole::Mouse) == 0,
            "zero-based mouse index did not map to the underlying HID device");
    require(cli::setupDeviceIndex(0, devices, keyboards, cli::SetupDeviceRole::Keyboard) == 2,
            "zero-based keyboard index did not map to the underlying HID device");
    require(!cli::setupDeviceIndex(1, devices, mice, cli::SetupDeviceRole::Mouse),
            "out-of-range setup index was accepted");

    cli::ConfiguredFlowDevice configuredMouse;
    configuredMouse.path = "/dev/hidraw9";
    configuredMouse.uniq = "mouse-serial";
    configuredMouse.vendorId = mouse.vendorId;
    configuredMouse.productId = mouse.productId;
    require(cli::configuredSetupDeviceIndex(devices, mice, configuredMouse) == 0,
            "saved setup selection did not match by stable serial");

    auto stalePathDevice = hidDevice("/dev/hidraw9", "Different mouse");
    stalePathDevice.uniq = "different-serial";
    stalePathDevice.productId = mouse.productId;
    auto movedMouse = mouse;
    movedMouse.path = "/dev/hidraw5";
    const auto resolved = cli::resolveConfiguredDevice(configuredMouse, {stalePathDevice, movedMouse});
    require(resolved && resolved->path == "/dev/hidraw5", "device resolution did not prefer matching serial over path");
    require(!cli::resolveConfiguredDevice(configuredMouse, {stalePathDevice}),
            "stale path matched a different device despite both serials being available");

    cli::ConfiguredFlowDevice pathOnly;
    pathOnly.path = "/dev/hidraw9";
    const auto pathResolved = cli::resolveConfiguredDevice(pathOnly, {stalePathDevice});
    require(pathResolved && pathResolved->path == "/dev/hidraw9", "path fallback failed when no serial was saved");

    auto mismatchedProduct = movedMouse;
    mismatchedProduct.productId++;
    require(!cli::configuredDeviceMatches(configuredMouse, mismatchedProduct),
            "serial match with a conflicting product ID was accepted");
    auto missingRuntimeSerial = mouse;
    missingRuntimeSerial.path = configuredMouse.path;
    missingRuntimeSerial.uniq.clear();
    require(cli::configuredDeviceMatches(configuredMouse, missingRuntimeSerial),
            "stored-path fallback failed when the current HID interface has no serial");
}

cli::SetupRuntime setupRuntime(bool interactive = false) {
    auto mouse = hidDevice("/dev/hidraw-test-mouse", "Logitech MX Master 3");
    mouse.uniq = "setup-mouse";
    mouse.productId = 0xb023;
    mouse.hasRelativeAxes = true;

    auto keyboard = hidDevice("/dev/hidraw-test-keyboard", "Logitech MX Keys");
    keyboard.uniq = "setup-keyboard";
    keyboard.productId = 0xb35b;
    keyboard.hasInputKeys = true;

    cli::SetupRuntime runtime;
    runtime.settingsPath = "test-settings.conf";
    runtime.settings.flowDevice = cli::ConfiguredFlowDevice{.path = mouse.path,
                                                            .hidName = mouse.hidName,
                                                            .uniq = mouse.uniq,
                                                            .vendorId = mouse.vendorId,
                                                            .productId = mouse.productId,
                                                            .lastKnownFlowChannel = 3};
    runtime.settings.keyboardDevice = cli::ConfiguredFlowDevice{.path = keyboard.path,
                                                                .hidName = keyboard.hidName,
                                                                .uniq = keyboard.uniq,
                                                                .vendorId = keyboard.vendorId,
                                                                .productId = keyboard.productId,
                                                                .lastKnownFlowChannel = std::nullopt};
    runtime.devices = {mouse, keyboard};
    runtime.interactive = interactive;
    runtime.inferFlowChannel = [](const std::string&, int, std::ostream*, std::string*) {
        return std::optional<int>{};
    };
    return runtime;
}

void testSetupWorkflowWithoutHardware() {
    std::string error;
    cli::SetupOptions options;
    auto dryRunRuntime = setupRuntime();
    int saveCalls = 0;
    dryRunRuntime.saveSettings = [&](const std::string&, const cli::DaemonSettings&) {
        ++saveCalls;
        return true;
    };
    dryRunRuntime.reportInputDevicePermissions = [](std::ostream&) {};
    require(cli::parseSetupOptions({"--dry-run"}, &options, &error), "dry-run setup options failed to parse");
    std::istringstream noInput;
    std::ostringstream dryRunOut;
    std::ostringstream dryRunErr;
    require(cli::runSetup(options, dryRunRuntime, noInput, dryRunOut, dryRunErr) == 0,
            "setup dry run failed: " + dryRunErr.str());
    require(saveCalls == 0, "setup dry run called the settings persistence dependency");
    require(dryRunOut.str().find("Dry run: no configuration changed") != std::string::npos,
            "setup dry run did not report that settings were unchanged");

    auto disableRuntime = setupRuntime();
    disableRuntime.saveSettings = [&](const std::string&, const cli::DaemonSettings& settings) {
        ++saveCalls;
        require(!settings.keyboardDevice, "--no-link-device did not clear the keyboard setting");
        return true;
    };
    disableRuntime.reportInputDevicePermissions = [](std::ostream&) {};
    require(cli::parseSetupOptions({"--dry-run", "--no-link-device"}, &options, &error),
            "dry-run no-link options failed to parse: " + error);
    std::ostringstream disableOut;
    std::ostringstream disableErr;
    require(cli::runSetup(options, disableRuntime, noInput, disableOut, disableErr) == 0,
            "dry-run no-link setup failed: " + disableErr.str());
    require(saveCalls == 0, "dry-run no-link setup persisted settings");
    require(disableRuntime.settings.keyboardDevice.has_value(),
            "dry-run no-link setup mutated the injected settings snapshot");
    require(disableOut.str().find("Keyboard link: disabled") != std::string::npos,
            "dry-run no-link setup did not show the requested change");

    auto invalidRuntime = setupRuntime();
    invalidRuntime.settings.flowDevice.reset();
    invalidRuntime.saveSettings = [&](const std::string&, const cli::DaemonSettings&) {
        ++saveCalls;
        return true;
    };
    require(cli::parseSetupOptions({"--mouse", "1"}, &options, &error), "invalid-index options did not parse");
    std::ostringstream invalidOut;
    std::ostringstream invalidErr;
    require(cli::runSetup(options, invalidRuntime, noInput, invalidOut, invalidErr) == 2,
            "setup accepted an out-of-range mouse index");
    require(invalidErr.str().find("zero-based indexes") != std::string::npos,
            "setup invalid-index error did not explain the valid index list");

    auto interactiveRuntime = setupRuntime(true);
    int interactiveSaveCalls = 0;
    interactiveRuntime.saveSettings = [&](const std::string&, const cli::DaemonSettings& settings) {
        ++interactiveSaveCalls;
        require(settings.keyboardDevice && settings.keyboardDevice->uniq == "setup-keyboard",
                "interactive yes/index choices did not retain the selected keyboard");
        return true;
    };
    interactiveRuntime.reportInputDevicePermissions = [](std::ostream&) {};
    require(cli::parseSetupOptions({}, &options, &error), "interactive setup defaults failed to parse");
    std::istringstream answers("\nmaybe\nyes\n0\nn\n");
    std::ostringstream interactiveOut;
    std::ostringstream interactiveErr;
    require(cli::runSetup(options, interactiveRuntime, answers, interactiveOut, interactiveErr) == 0,
            "interactive setup failed: " + interactiveErr.str());
    require(interactiveSaveCalls == 1, "interactive setup did not persist once");
    require(interactiveErr.str().find("Please answer yes or no") != std::string::npos,
            "interactive setup did not reject an invalid yes/no answer");

    auto declineRuntime = setupRuntime(true);
    declineRuntime.saveSettings = [&](const std::string&, const cli::DaemonSettings& settings) {
        require(!settings.keyboardDevice, "interactive no choice did not clear the saved keyboard link");
        return true;
    };
    declineRuntime.reportInputDevicePermissions = [](std::ostream&) {};
    std::istringstream declineAnswers("\nno\nn\n");
    std::ostringstream declineOut;
    std::ostringstream declineErr;
    require(cli::runSetup(options, declineRuntime, declineAnswers, declineOut, declineErr) == 0,
            "interactive no-link setup failed: " + declineErr.str());
    require(declineOut.str().find("Keyboard link: disabled") != std::string::npos,
            "interactive no choice did not report keyboard linking disabled");
}

void testControlProtocolHelpers() {
    const auto fields = cli::parseControlFields("ok connected=1 peer=desktop peer=workstation count=4\n");
    require(fields.at("connected") == "1" && fields.at("peer") == "workstation" && fields.at("count") == "4",
            "control fields did not parse consistently");

    const std::string expectedStatus =
        "Daemon: running\n"
        "Flow: connected\n"
        "Pairing: paired\n"
        "Peer: desktop (192.168.1.20)\n"
        "Flow channel: 2 (slot 3)\n"
        "Peer channel: 1\n"
        "Advertising: active (pairing)\n"
        "Clipboard: pending text/plain (id clip-1)\n"
        "Session: 12 frame(s), key key-1\n";
    const auto human = cli::formatHumanStatus(
        "ok connected=1 paired=true peer=desktop peerAddress=192.168.1.20 flowChannel=2 flowSlot=3 peerChannel=1 "
        "advertising=1 pairing=1 clipboardPending=1 clipboardFormat=text/plain clipboardId=clip-1 "
        "sessionFrames=12 sessionKeyId=key-1\n");
    require(human == expectedStatus, "human-readable status formatting mismatch");

    std::uint64_t size = 0;
    require(cli::parseControlSize({{"size", "67108864"}}, "size", 64ULL * 1024 * 1024, &size) &&
                size == 64ULL * 1024 * 1024,
            "maximum control clipboard size was rejected");
    require(!cli::parseControlSize({{"size", "67108865"}}, "size", 64ULL * 1024 * 1024, &size),
            "control clipboard size above 64 MiB was accepted");

    cli::Bytes chunk;
    std::string error;
    require(cli::parseClipboardChunk("ok type=text-chunk clipboardId=clip-1 offset=0 totalSize=2 hex=6869\n", "text-chunk",
                                     "clip-1", 0, 2, &chunk, &error),
            "valid clipboard chunk failed validation: " + error);
    require(chunk == "hi", "clipboard chunk payload decode mismatch");
    require(cli::makeClipboardAckRequest("clip-1") == "clipboard ack clipboardId=clip-1\n",
            "clipboard acknowledgement request mismatch");
    require(cli::isClipboardAckSuccess("ok clipboard acknowledged\n"),
            "successful clipboard acknowledgement was not recognized");
    require(!cli::isClipboardAckSuccess("ok unrelated command\n"),
            "unrelated success response was accepted as a clipboard acknowledgement");
    require(!cli::isClipboardAckSuccess("ok clipboard acknowledged-no\n"),
            "malformed acknowledgement token was accepted");

    require(!cli::parseClipboardChunk("ok type=text-chunk clipboardId=other offset=0 totalSize=2 hex=6869\n",
                                      "text-chunk", "clip-1", 0, 2, &chunk, &error),
            "clipboard chunk with wrong clipboard ID was accepted");
    require(chunk.empty(), "failed clipboard chunk parsing left stale output data");
    require(!cli::parseClipboardChunk("ok type=text-chunk clipboardId=clip-1 offset=1 totalSize=2 hex=6869\n",
                                      "text-chunk", "clip-1", 0, 2, &chunk, &error),
            "clipboard chunk with wrong offset was accepted");
    require(!cli::parseClipboardChunk("ok type=text-chunk clipboardId=clip-1 offset=0 totalSize=2 hex=6x\n",
                                      "text-chunk", "clip-1", 0, 2, &chunk, &error),
            "clipboard chunk with invalid hex was accepted");
    require(!cli::parseClipboardChunk("ok type=text-chunk clipboardId=clip-1 offset=0 totalSize=67108865 hex=00\n",
                                      "text-chunk", "clip-1", 0, 67108865, &chunk, &error),
            "clipboard transfer above 64 MiB was accepted");

    const std::string oversizedHex(256 * 1024 * 2 + 2, 'a');
    const std::string oversizedResponse = "ok type=text-chunk clipboardId=clip-1 offset=0 totalSize=300000 hex=" +
                                          oversizedHex + "\n";
    require(!cli::parseClipboardChunk(oversizedResponse, "text-chunk", "clip-1", 0, 300000, &chunk, &error),
            "clipboard chunk larger than the chunk bound was accepted");
}

}  // namespace

int main() {
    try {
        testOptionParsing();
        testSetupDeviceSelectionAndIdentity();
        testSetupWorkflowWithoutHardware();
        testControlProtocolHelpers();
    } catch (const std::exception& exception) {
        std::cerr << "CLI behavior test failed: " << exception.what() << "\n";
        return 1;
    }
    return 0;
}
