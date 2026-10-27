#include "logi/flow/cli/CliSetup.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/CliCommandOptions.hpp"
#include "logi/flow/cli/CliUsage.hpp"
#include "logi/flow/cli/DaemonSettings.hpp"
#include "logi/flow/cli/DeviceIdentity.hpp"
#include "logi/flow/cli/HidSwitch.hpp"
#include "logi/flow/cli/SetupDeviceSelection.hpp"

#include <unistd.h>

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>

namespace logi::flow::cli {

namespace {

bool hasTerminalInput() {
    return isatty(STDIN_FILENO) != 0;
}

void listDevices(const std::vector<HidRawDeviceInfo>& devices, std::ostream& out,
                 const std::vector<std::size_t>& indices, SetupDeviceRole role,
                 const std::optional<ConfiguredFlowDevice>& configured) {
    out << (role == SetupDeviceRole::Mouse ? "Available Logitech mice:\n"
                                          : "Available Logitech keyboard link devices:\n");
    const auto configuredDevice = configuredSetupDeviceIndex(devices, indices, configured);
    for (std::size_t setupIndex = 0; setupIndex < indices.size(); ++setupIndex) {
        const std::size_t deviceIndex = indices[setupIndex];
        const auto& device = devices[deviceIndex];
        out << "  [" << setupIndex << "] " << device.hidName;
        if (!device.uniq.empty())
            out << "  serial=" << device.uniq;
        if (configuredDevice == deviceIndex)
            out << (role == SetupDeviceRole::Mouse ? "  [configured mouse]" : "  [configured link device]");
        if (access(device.path.c_str(), R_OK | W_OK) != 0)
            out << "  [no read/write access]";
        out << "\n";
    }
    if (indices.empty())
        out << "  none found\n";
}

void checkInputDevicePermissions(std::ostream& out) {
    std::error_code ec;
    const std::filesystem::path inputDir("/dev/input");
    if (!std::filesystem::is_directory(inputDir, ec))
        return;

    bool foundEventNode = false;
    bool foundReadableEventNode = false;
    for (std::filesystem::directory_iterator it(inputDir, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (name.rfind("event", 0) != 0)
            continue;
        foundEventNode = true;
        if (access(it->path().c_str(), R_OK) == 0) {
            foundReadableEventNode = true;
            break;
        }
    }
    if (foundEventNode && !foundReadableEventNode) {
        out << "Note: no /dev/input/event* node is readable; UI edge detection may require the input group.\n"
            << "      sudo usermod -aG input \"$USER\" (then log out and back in)\n";
    }
}

std::optional<std::size_t> parseDeviceIndex(const std::string& value, const std::vector<HidRawDeviceInfo>& devices,
                                            const std::vector<std::size_t>& indices, SetupDeviceRole expectedRole,
                                            std::ostream& err, const char* optionName) {
    const auto parsed = parseInt(value);
    if (!parsed) {
        err << "invalid " << optionName
            << " index; use one of the zero-based indexes listed by `logi-flow-cli setup`\n";
        return std::nullopt;
    }
    const auto selected = setupDeviceIndex(*parsed, devices, indices, expectedRole);
    if (!selected) {
        err << "invalid " << optionName
            << " index; use one of the zero-based indexes listed by `logi-flow-cli setup`\n";
        return std::nullopt;
    }
    return selected;
}

std::optional<std::size_t> promptForDevice(const char* prompt, const std::vector<HidRawDeviceInfo>& devices,
                                           const std::vector<std::size_t>& indices, SetupDeviceRole role,
                                           std::optional<std::size_t> defaultIndex, std::istream& in, std::ostream& out,
                                           std::ostream& err) {
    std::ostringstream suffix;
    const auto defaultSetupIndex = defaultIndex ? std::ranges::find(indices, *defaultIndex) : indices.end();
    if (defaultSetupIndex != indices.end())
        suffix << " [" << std::distance(indices.begin(), defaultSetupIndex) << "]";
    out << prompt << suffix.str() << ": " << std::flush;

    std::string response;
    if (!std::getline(in, response)) {
        err << "could not read setup selection\n";
        return std::nullopt;
    }
    response = trim(response);
    if (response.empty())
        return defaultIndex;
    return parseDeviceIndex(response, devices, indices, role,
                            err, role == SetupDeviceRole::Mouse ? "--mouse" : "--keyboard");
}

std::optional<bool> promptForLinkDevice(bool defaultEnabled, std::istream& in, std::ostream& out,
                                        std::ostream& err) {
    while (true) {
        out << "Enable a keyboard link device? [" << (defaultEnabled ? "Y/n" : "y/N") << "] " << std::flush;
        std::string response;
        if (!std::getline(in, response)) {
            err << "could not read link-device selection\n";
            return std::nullopt;
        }
        if (const auto choice = parseLinkDeviceChoice(response, defaultEnabled))
            return choice;
        err << "Please answer yes or no.\n";
    }
}

ConfiguredFlowDevice makeConfiguredDevice(const HidRawDeviceInfo& device, std::optional<int> channel = std::nullopt) {
    ConfiguredFlowDevice result;
    result.path = device.path;
    result.hidName = device.hidName;
    result.uniq = device.uniq;
    result.vendorId = device.vendorId;
    result.productId = device.productId;
    result.lastKnownFlowChannel = channel;
    return result;
}

bool confirmStart(std::istream& in, std::ostream& out) {
    out << "Start the daemon now in this terminal? [y/N] " << std::flush;
    std::string answer;
    if (!std::getline(in, answer))
        return false;
    answer = lower(trim(answer));
    return answer == "y" || answer == "yes";
}

}  // namespace

int runSetup(const SetupOptions& options, SetupRuntime& runtime, std::istream& in, std::ostream& out,
             std::ostream& err, bool* startDaemon) {
    if (startDaemon != nullptr)
        *startDaemon = false;
    const bool dryRun = options.dryRun;
    const bool disableLinkDevice = options.disableLinkDevice;
    const std::optional<int> requestedChannel = options.channel;

    const std::string& settingsPath = runtime.settingsPath;
    DaemonSettings settings = runtime.settings;
    const auto& devices = runtime.devices;
    const auto mouseIndices = setupDeviceIndices(devices, SetupDeviceRole::Mouse);
    const auto keyboardIndices = setupDeviceIndices(devices, SetupDeviceRole::Keyboard);
    listDevices(devices, out, mouseIndices, SetupDeviceRole::Mouse, settings.flowDevice);
    if (mouseIndices.empty()) {
        err << "No Logitech mice found. Connect a mouse and run `logi-flow-cli setup` again.\n";
        return dryRun ? 0 : 1;
    }

    if (dryRun && !options.mouseIndex && !options.keyboardIndex && !requestedChannel && !disableLinkDevice) {
        out << "Dry run: no configuration changed. Settings file: " << settingsPath << "\n";
        if (runtime.reportInputDevicePermissions)
            runtime.reportInputDevicePermissions(out);
        return 0;
    }

    const bool interactive = runtime.interactive;
    auto selectedMouse = configuredSetupDeviceIndex(devices, mouseIndices, settings.flowDevice);
    auto selectedKeyboard = configuredSetupDeviceIndex(devices, keyboardIndices, settings.keyboardDevice);
    bool mouseWasSelected = false;
    bool keyboardWasSelected = false;

    if (options.mouseIndex) {
        selectedMouse = parseDeviceIndex(*options.mouseIndex, devices, mouseIndices, SetupDeviceRole::Mouse, err,
                                         "--mouse");
        if (!selectedMouse)
            return 2;
        mouseWasSelected = true;
    } else if (interactive) {
        const auto selection = promptForDevice("Flow mouse index (Enter keeps the current device)", devices,
                                               mouseIndices, SetupDeviceRole::Mouse, selectedMouse, in, out, err);
        if (!selection)
            return 2;
        selectedMouse = selection;
        mouseWasSelected = true;
    } else if (!selectedMouse && !dryRun) {
        err << "No Flow mouse selected. Run interactively or pass --mouse INDEX; see `logi-flow-cli help setup`.\n";
        return 2;
    }

    bool enableLinkDevice = settings.keyboardDevice.has_value();
    if (disableLinkDevice) {
        enableLinkDevice = false;
        keyboardWasSelected = true;
    } else if (options.keyboardIndex) {
        enableLinkDevice = true;
        keyboardWasSelected = true;
    } else if (interactive) {
        const auto linkChoice = promptForLinkDevice(enableLinkDevice, in, out, err);
        if (!linkChoice)
            return 2;
        enableLinkDevice = *linkChoice;
        keyboardWasSelected = true;
    }

    if (enableLinkDevice) {
        listDevices(devices, out, keyboardIndices, SetupDeviceRole::Keyboard, settings.keyboardDevice);
        if (keyboardIndices.empty()) {
            err << "No Logitech keyboards found; cannot enable a keyboard link device.\n";
            return 1;
        }
        if (options.keyboardIndex) {
            selectedKeyboard = parseDeviceIndex(*options.keyboardIndex, devices, keyboardIndices,
                                                SetupDeviceRole::Keyboard, err, "--keyboard");
            if (!selectedKeyboard)
                return 2;
        } else if (interactive) {
            if (!selectedKeyboard && keyboardIndices.size() == 1)
                selectedKeyboard = keyboardIndices.front();
            const auto selection = promptForDevice("Keyboard link device index (Enter keeps the current device)",
                                                   devices, keyboardIndices, SetupDeviceRole::Keyboard, selectedKeyboard,
                                                   in, out, err);
            if (!selection)
                return 2;
            selectedKeyboard = selection;
        } else if (!selectedKeyboard) {
            err << "Keyboard linking was requested but no keyboard is configured. Pass --keyboard INDEX.\n";
            return 2;
        }
    } else if (keyboardWasSelected) {
        selectedKeyboard.reset();
        settings.keyboardDevice.reset();
    }

    if (selectedMouse) {
        const auto& mouse = devices[*selectedMouse];
        std::optional<int> flowChannel = requestedChannel;
        std::string inferenceMessage;
        if (!flowChannel && mouseWasSelected && runtime.inferFlowChannel)
            flowChannel = runtime.inferFlowChannel(mouse.path, 1000, &err, &inferenceMessage);
        if (!flowChannel && settings.flowDevice && configuredDeviceMatches(*settings.flowDevice, mouse))
            flowChannel = settings.flowDevice->lastKnownFlowChannel;

        if (!flowChannel && interactive && mouseWasSelected) {
            out << "Could not infer the Flow channel";
            if (!inferenceMessage.empty())
                out << " (" << inferenceMessage << ")";
            out << ". Enter a channel in the range 0..255: " << std::flush;
            std::string response;
            if (!std::getline(in, response))
                return 2;
            const auto parsed = parseInt(trim(response));
            if (parsed && *parsed >= 0 && *parsed <= 255)
                flowChannel = parsed;
        }
        if (!flowChannel && mouseWasSelected && !dryRun) {
            err << "Could not determine the Flow channel for " << mouse.path
                << ". Check HID permissions or rerun with --channel N.\n";
            return 1;
        }
        if (flowChannel && (mouseWasSelected || requestedChannel.has_value()))
            settings.flowDevice = makeConfiguredDevice(mouse, flowChannel);
        out << "Flow mouse: " << mouse.hidName;
        if (!mouse.uniq.empty())
            out << " serial=" << mouse.uniq;
        if (flowChannel)
            out << " channel=" << *flowChannel;
        if (access(mouse.path.c_str(), R_OK | W_OK) != 0)
            out << " [warning: no read/write permission]";
        out << "\n";
    } else if (!dryRun) {
        err << "A Flow mouse is required; select one with --mouse INDEX.\n";
        return 2;
    }

    if (enableLinkDevice && keyboardWasSelected) {
        if (selectedKeyboard)
            settings.keyboardDevice = makeConfiguredDevice(devices[*selectedKeyboard]);
        else
            settings.keyboardDevice.reset();
    }
    if (selectedKeyboard) {
        const auto& keyboard = devices[*selectedKeyboard];
        out << "Keyboard link device: " << keyboard.hidName;
        if (!keyboard.uniq.empty())
            out << " serial=" << keyboard.uniq;
        if (access(keyboard.path.c_str(), R_OK | W_OK) != 0)
            out << " [warning: no read/write permission]";
        out << "\n";
    } else {
        out << "Keyboard link: disabled\n";
    }

    if (dryRun) {
        out << "Dry run: no configuration changed. Settings file: " << settingsPath << "\n";
        if (runtime.reportInputDevicePermissions)
            runtime.reportInputDevicePermissions(out);
        return 0;
    }
    if (!runtime.saveSettings || !runtime.saveSettings(settingsPath, settings)) {
        err << "Failed to save device settings to " << settingsPath << "\n";
        return 1;
    }

    out << "Saved device settings to " << settingsPath << "\n";
    if (runtime.reportInputDevicePermissions)
        runtime.reportInputDevicePermissions(out);

    if (options.start) {
        if (startDaemon != nullptr)
            *startDaemon = true;
    } else if (interactive && confirmStart(in, out)) {
        if (startDaemon != nullptr)
            *startDaemon = true;
    }
    return 0;
}

int commandSetup(const Args& args, std::ostream& out, std::ostream& err, bool* startDaemon) {
    if (startDaemon != nullptr)
        *startDaemon = false;
    SetupOptions options;
    std::string optionError;
    if (!parseSetupOptions(args, &options, &optionError)) {
        err << optionError << "\n";
        return 2;
    }
    if (options.help) {
        static_cast<void>(usageForTopic("setup", out));
        return 0;
    }

    SetupRuntime runtime;
    runtime.settingsPath = defaultDaemonSettingsFilePath();
    runtime.settings = loadDaemonSettings(runtime.settingsPath);
    runtime.devices = enumerateHidrawDevices();
    runtime.interactive = hasTerminalInput();
    runtime.inferFlowChannel = [](const std::string& path, int timeoutMs, std::ostream* inferErr,
                                  std::string* message) {
        return inferFlowChannelFromHidDevice(path, timeoutMs, inferErr, message);
    };
    runtime.saveSettings = saveDaemonSettings;
    runtime.reportInputDevicePermissions = checkInputDevicePermissions;
    return runSetup(options, runtime, std::cin, out, err, startDaemon);
}

}  // namespace logi::flow::cli
