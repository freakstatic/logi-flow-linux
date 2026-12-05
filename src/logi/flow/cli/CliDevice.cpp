#include "logi/flow/cli/CliDevice.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/CliOptionParser.hpp"
#include "logi/flow/cli/CliUsage.hpp"
#include "logi/flow/cli/DaemonSettings.hpp"
#include "logi/flow/cli/DeviceIdentity.hpp"
#include "logi/flow/cli/HidSwitch.hpp"
#include "logi/flow/cli/LocalControlClient.hpp"
#include "logi/flow/cli/SocketUtil.hpp"

#include <sys/socket.h>

#include <array>
#include <optional>
#include <sstream>

namespace logi::flow::cli {

namespace {

constexpr int kDefaultControlPort{59900};

enum class DeviceRole {
    Mouse,
    Keyboard,
};

[[nodiscard]] std::string_view roleName(DeviceRole role) {
    return role == DeviceRole::Mouse ? "mouse" : "keyboard";
}

std::string deviceTokenValue(const Args& args, std::string_view bareName, std::string_view optionName) {
    std::string optionValue = argValue(args, std::string(optionName));
    if (!optionValue.empty())
        return optionValue;
    return tokenValue(args, std::string(bareName));
}

bool hasDeviceFlag(const Args& args, std::string_view bareName, std::string_view optionName) {
    return hasArg(args, std::string(optionName)) || hasArg(args, std::string(bareName));
}

std::optional<DeviceRole> parseRequestedRole(const Args& args, std::ostream& err) {
    const std::string role = lower(deviceTokenValue(args, "kind", "--kind"));
    if (role.empty())
        return std::nullopt;
    if (role == "mouse")
        return DeviceRole::Mouse;
    if (role == "keyboard")
        return DeviceRole::Keyboard;
    err << "invalid --kind; use mouse or keyboard\n";
    return std::nullopt;
}

std::optional<HidRawDeviceInfo> findDeviceByArgs(const Args& args, std::ostream& err) {
    const std::string path = !deviceTokenValue(args, "flow-device", "--flow-device").empty()
                                 ? deviceTokenValue(args, "flow-device", "--flow-device")
                             : !deviceTokenValue(args, "device", "--device").empty()
                                 ? deviceTokenValue(args, "device", "--device")
                                 : deviceTokenValue(args, "path", "--path");
    const std::string indexValue = deviceTokenValue(args, "index", "--index");
    const auto devices = enumerateHidrawDevices();

    if (!path.empty()) {
        for (const auto& device : devices) {
            if (device.path == path)
                return device;
        }
        err << "device not found: " << path << "\n";
        return std::nullopt;
    }

    if (!indexValue.empty()) {
        const auto index = parseInt(indexValue);
        if (!index || *index < 0 || static_cast<std::size_t>(*index) >= devices.size()) {
            err << "invalid --index; run hid-list first\n";
            return std::nullopt;
        }
        return devices[static_cast<std::size_t>(*index)];
    }

    err << "device add requires --path /dev/hidrawN, --device /dev/hidrawN, --flow-device /dev/hidrawN, or --index N\n";
    return std::nullopt;
}

ConfiguredFlowDevice toConfiguredDevice(const HidRawDeviceInfo& device, std::optional<std::uint32_t> flowChannel) {
    ConfiguredFlowDevice configured;
    configured.path = device.path;
    configured.hidName = device.hidName;
    configured.uniq = device.uniq;
    configured.vendorId = device.vendorId;
    configured.productId = device.productId;
    configured.lastKnownFlowChannel = flowChannel;
    return configured;
}

std::optional<DeviceRole> inferDeviceRole(const HidRawDeviceInfo& device) {
    if (looksLikeKeyboardDevice(device))
        return DeviceRole::Keyboard;

    std::string ignoredMessage;
    if (inferFlowChannelFromHidDevice(device.path, 250, nullptr, &ignoredMessage).has_value())
        return DeviceRole::Mouse;

    if (looksLikePointerDevice(device))
        return DeviceRole::Mouse;
    return std::nullopt;
}

std::optional<DeviceRole> inferSavedRoleForRemoval(const Args& args, const DaemonSettings& settings,
                                                   std::ostream& err) {
    const std::string path = !deviceTokenValue(args, "flow-device", "--flow-device").empty()
                                 ? deviceTokenValue(args, "flow-device", "--flow-device")
                             : !deviceTokenValue(args, "device", "--device").empty()
                                 ? deviceTokenValue(args, "device", "--device")
                                 : deviceTokenValue(args, "path", "--path");
    if (!path.empty()) {
        if (settings.flowDevice.has_value() && settings.flowDevice->path == path)
            return DeviceRole::Mouse;
        if (settings.keyboardDevice.has_value() && settings.keyboardDevice->path == path)
            return DeviceRole::Keyboard;
        for (const auto& device : enumerateHidrawDevices()) {
            if (device.path != path)
                continue;
            if (settings.flowDevice.has_value() && configuredDeviceMatches(settings.flowDevice.value(), device))
                return DeviceRole::Mouse;
            if (settings.keyboardDevice.has_value() && configuredDeviceMatches(settings.keyboardDevice.value(), device))
                return DeviceRole::Keyboard;
        }
        err << "device is not configured: " << path << "\n";
        return std::nullopt;
    }

    const std::string indexValue = deviceTokenValue(args, "index", "--index");
    if (!indexValue.empty()) {
        const auto index = parseInt(indexValue);
        const auto devices = enumerateHidrawDevices();
        if (!index || *index < 0 || static_cast<std::size_t>(*index) >= devices.size()) {
            err << "invalid --index; run hid-list first\n";
            return std::nullopt;
        }
        const auto& device = devices[static_cast<std::size_t>(*index)];
        if (settings.flowDevice.has_value() && configuredDeviceMatches(settings.flowDevice.value(), device))
            return DeviceRole::Mouse;
        if (settings.keyboardDevice.has_value() && configuredDeviceMatches(settings.keyboardDevice.value(), device))
            return DeviceRole::Keyboard;
        err << "device is not configured: " << device.path << "\n";
        return std::nullopt;
    }

    if (settings.flowDevice.has_value() && !settings.keyboardDevice.has_value())
        return DeviceRole::Mouse;
    if (!settings.flowDevice.has_value() && settings.keyboardDevice.has_value())
        return DeviceRole::Keyboard;

    err << "device remove requires --path /dev/hidrawN, --device /dev/hidrawN, --index N, or --all\n";
    return std::nullopt;
}

std::string deviceMode(const Args& args) {
    for (const auto& arg : args) {
        if (!startsWith(arg, "--")) {
            if (arg == "device")
                continue;
            return arg;
        }
    }
    return "show";
}

std::string deviceControlHost(const Args& args) {
    std::string host = argValue(args, "--control-host");
    if (host.empty())
        host = argValue(args, "--host");
    if (host.empty())
        host = "127.0.0.1";
    return host;
}

std::optional<int> deviceControlPort(const Args& args) {
    std::string value = argValue(args, "--control-port");
    if (value.empty())
        value = argValue(args, "--port");
    if (value.empty())
        return kDefaultControlPort;
    return parseInt(value);
}

bool hasControlDelimiter(std::string_view value) {
    return std::ranges::any_of(value, [](unsigned char c) { return std::isspace(c) || c == '\r' || c == '\n'; });
}

std::optional<std::string> buildDeviceControlRequest(const Args& args, const std::string& mode, std::ostream& err) {
    if (hasControlDelimiter(mode)) {
        err << "invalid device control mode\n";
        return std::nullopt;
    }
    std::ostringstream request;
    request << "device " << mode;
    if (hasDeviceFlag(args, "all", "--all"))
        request << " all";
    if (const std::string kind = deviceTokenValue(args, "kind", "--kind"); !kind.empty()) {
        if (hasControlDelimiter(kind)) {
            err << "invalid --kind value\n";
            return std::nullopt;
        }
        request << " kind=" << kind;
    }
    if (const std::string path = !deviceTokenValue(args, "flow-device", "--flow-device").empty()
                                     ? deviceTokenValue(args, "flow-device", "--flow-device")
                                 : !deviceTokenValue(args, "device", "--device").empty()
                                     ? deviceTokenValue(args, "device", "--device")
                                     : deviceTokenValue(args, "path", "--path");
        !path.empty()) {
        if (hasControlDelimiter(path)) {
            err << "invalid device path value\n";
            return std::nullopt;
        }
        request << " path=" << path;
    }
    if (const std::string index = deviceTokenValue(args, "index", "--index"); !index.empty()) {
        if (hasControlDelimiter(index)) {
            err << "invalid --index value\n";
            return std::nullopt;
        }
        request << " index=" << index;
    }
    request << "\n";
    return request.str();
}

std::optional<bool> trySendDeviceCommandToDaemon(const Args& args, const std::string& mode, std::ostream& out,
                                                 std::ostream& err) {
    const std::string host = deviceControlHost(args);
    const auto port = deviceControlPort(args);
    if (!port || *port <= 0 || *port > 65535) {
        err << "invalid control host/port\n";
        return false;
    }

    const auto request = buildDeviceControlRequest(args, mode, err);
    if (!request)
        return false;

    std::ostringstream connectError;
    LocalControlClient client(host, *port, {.connectMs = 500, .writeMs = 2000, .readMs = 30000}, connectError);
    const auto exchange = client.exchange(*request);
    if (exchange.status == ControlExchangeStatus::ConnectFailed)
        return std::nullopt;
    if (!exchange.complete()) {
        client.reportFailure(exchange, err);
        return false;
    }

    const Bytes& reply = exchange.response;
    out << reply;
    if (!reply.ends_with('\n'))
        out << '\n';
    out.flush();

    return startsWith(reply, "ok") || startsWith(reply, "defer:");
}

}

DeviceCommandResult handleDeviceSettingsCommand(const Args& rawArgs,
                                                const std::function<Bytes()>& reloadRuntimeDeviceSettings,
                                                std::ostream& log, std::ostream& err) {
    Args args = rawArgs;
    if (!args.empty() && args.front() == "device")
        args.erase(args.begin());

    const std::string mode = deviceMode(args);
    const std::string settingsFile = defaultDaemonSettingsFilePath();
    DaemonSettings settings = loadDaemonSettings(settingsFile);

    if (mode == "remove" || mode == "clear") {
        const bool removeAll = hasDeviceFlag(args, "all", "--all");
        const bool removedKeyboard = removeAll ? settings.keyboardDevice.has_value() : false;
        if (removeAll) {
            if (!removeDaemonSettingsFile(settingsFile))
                return {.reply = Bytes("error failed to remove settings " + settingsFile + "\n")};
            if (removedKeyboard && reloadRuntimeDeviceSettings) {
                const Bytes reloadReply = reloadRuntimeDeviceSettings();
                if (!startsWith(reloadReply, "ok"))
                    return {.reply = reloadReply};
            }
            return {.reply = Bytes("ok removed daemon settings " + settingsFile + "\n"),
                    .refreshSessions = removedKeyboard};
        }

        std::ostringstream validationErrors;
        const auto requestedRole = parseRequestedRole(args, validationErrors);
        if (!deviceTokenValue(args, "kind", "--kind").empty() && !requestedRole.has_value())
            return {.reply = Bytes("error " + trim(validationErrors.str()) + "\n")};
        const auto roleToRemove =
            requestedRole.has_value() ? requestedRole : inferSavedRoleForRemoval(args, settings, validationErrors);
        if (!roleToRemove.has_value())
            return {.reply = Bytes("error " + trim(validationErrors.str()) + "\n")};
        const DeviceRole role = roleToRemove.value();
        const bool refreshSessions = role == DeviceRole::Keyboard;

        if (role == DeviceRole::Mouse)
            settings.flowDevice.reset();
        else
            settings.keyboardDevice.reset();

        if (!settings.flowDevice.has_value() && !settings.keyboardDevice.has_value()) {
            if (!removeDaemonSettingsFile(settingsFile))
                return {.reply = Bytes("error failed to remove settings " + settingsFile + "\n")};
        } else if (!saveDaemonSettings(settingsFile, settings)) {
            return {.reply = Bytes("error failed to save settings " + settingsFile + "\n")};
        }

        if (refreshSessions && reloadRuntimeDeviceSettings) {
            const Bytes reloadReply = reloadRuntimeDeviceSettings();
            if (!startsWith(reloadReply, "ok"))
                return {.reply = reloadReply};
        }
        return {.reply = Bytes("ok removed " + std::string(roleName(role)) + " device from " + settingsFile + "\n"),
                .refreshSessions = refreshSessions};
    }

    if (mode == "add" || mode == "set") {
        std::ostringstream validationErrors;
        const auto requestedRole = parseRequestedRole(args, validationErrors);
        if (!deviceTokenValue(args, "kind", "--kind").empty() && !requestedRole.has_value())
            return {.reply = Bytes("error " + trim(validationErrors.str()) + "\n")};

        const auto device = findDeviceByArgs(args, validationErrors);
        if (!device.has_value())
            return {.reply = Bytes("error " + trim(validationErrors.str()) + "\n")};
        if (!device->isLogitech)
            return {.reply = Bytes("error device is not a Logitech HID device: " + device->path + "\n")};

        const auto inferredRole = inferDeviceRole(device.value());
        if (!inferredRole.has_value()) {
            return {.reply =
                        Bytes("error could not infer device role for " + device->path + " " + device->hidName + "\n")};
        }

        const DeviceRole role = requestedRole.value_or(inferredRole.value());
        if (requestedRole.has_value() && requestedRole.value() != inferredRole.value()) {
            return {.reply = Bytes("error requested --kind=" + std::string(roleName(requestedRole.value())) +
                                   " does not match inferred role " + std::string(roleName(inferredRole.value())) +
                                   " for " + device->path + " " + device->hidName + "\n")};
        }

        std::string hidMessage;
        std::optional<std::uint32_t> flowChannel;
        {
            flowChannel = inferFlowChannelFromHidDevice(device->path, role == DeviceRole::Mouse ? 1000 : 250,
                                                        &validationErrors, &hidMessage);
            if (role == DeviceRole::Mouse && !flowChannel.has_value()) {
                return {.reply = Bytes("error failed to infer Flow channel from " + device->path + ": " + hidMessage +
                                       "\n")};
            }
        }

        if (role == DeviceRole::Mouse)
            settings.flowDevice = toConfiguredDevice(device.value(), flowChannel);
        else
            settings.keyboardDevice = toConfiguredDevice(device.value(), flowChannel);

        if (!saveDaemonSettings(settingsFile, settings))
            return {.reply = Bytes("error failed to save settings " + settingsFile + "\n")};

        const bool refreshSessions = role == DeviceRole::Keyboard;
        if (refreshSessions && reloadRuntimeDeviceSettings) {
            const Bytes reloadReply = reloadRuntimeDeviceSettings();
            if (!startsWith(reloadReply, "ok"))
                return {.reply = reloadReply};
        }

        std::ostringstream reply;
        reply << "ok saved " << roleName(role) << " device path=" << device->path << " name=" << device->hidName;
        if (!device->uniq.empty())
            reply << " uniq=" << device->uniq;
        if (flowChannel.has_value())
            reply << " flowChannel=" << flowChannel.value();
        reply << " settings=" << settingsFile << "\n";
        return {.reply = reply.str(), .refreshSessions = refreshSessions};
    }

    log << "unsupported device control mode: " << mode << "\n";
    return {.reply = Bytes("error unsupported device command: " + mode + "\n")};
}

int commandDevice(const Args& args, std::ostream& out, std::ostream& err) {
    if (hasArg(args, "--help") || hasArg(args, "-h")) {
        static_cast<void>(usageForTopic("device", out));
        return 0;
    }

    const std::string mode = deviceMode(args);
    Args optionArgs;
    bool skippedMode = false;
    for (const auto& token : args) {
        if (!skippedMode && token == mode) {
            skippedMode = true;
            continue;
        }
        optionArgs.push_back(token);
    }
    if (mode == "show" || mode == "status") {
        std::string optionError;
        if (!parseCliOptions(optionArgs, {{"--raw", false}}, false, "device show", &optionError)) {
            err << optionError << "\n";
            return 2;
        }
    } else if (mode == "remove" || mode == "clear" || mode == "add" || mode == "set") {
        std::string optionError;
        if (!parseCliOptions(optionArgs,
                             {{"--path", true},
                              {"--device", true},
                              {"--flow-device", true},
                              {"--index", true},
                              {"--kind", true},
                              {"--all", false},
                              {"--host", true},
                              {"--port", true},
                              {"--control-host", true},
                              {"--control-port", true}},
                             false, "device", &optionError)) {
            err << optionError << "\n";
            return 2;
        }
    }

    const std::string settingsFile = defaultDaemonSettingsFilePath();
    DaemonSettings settings = loadDaemonSettings(settingsFile);

    if (mode == "show" || mode == "status") {
        if (hasArg(args, "--raw")) {
            out << "settingsFile=" << settingsFile << "\n";
            if (settings.flowDevice.has_value()) {
                const auto resolved = resolveConfiguredFlowDevice(settings);
                out << "flowDevice.path=" << settings.flowDevice->path << "\n"
                    << "flowDevice.name=" << settings.flowDevice->hidName << "\n"
                    << "flowDevice.uniq=" << settings.flowDevice->uniq << "\n"
                    << "flowDevice.resolved=" << (resolved.has_value() ? resolved->path : "missing") << "\n";
            } else {
                out << "flowDevice=unset\n";
            }
            if (settings.keyboardDevice.has_value()) {
                const auto resolved = resolveConfiguredKeyboardDevice(settings);
                out << "keyboardDevice.path=" << settings.keyboardDevice->path << "\n"
                    << "keyboardDevice.name=" << settings.keyboardDevice->hidName << "\n"
                    << "keyboardDevice.uniq=" << settings.keyboardDevice->uniq << "\n"
                    << "keyboardDevice.resolved=" << (resolved.has_value() ? resolved->path : "missing") << "\n";
            } else {
                out << "keyboardDevice=unset\n";
            }
            return 0;
        }
        auto printDevice = [&](std::string_view label, const std::optional<ConfiguredFlowDevice>& configured,
                               const std::optional<HidRawDeviceInfo>& resolved) {
            out << label << ": ";
            if (!configured.has_value()) {
                out << "not configured\n";
                return;
            }
            out << (configured->hidName.empty() ? configured->path : configured->hidName);
            if (resolved.has_value())
                out << "  (" << resolved->path << ", connected)";
            else
                out << "  (" << configured->path << ", disconnected)";
            if (!configured->uniq.empty())
                out << "  serial=" << configured->uniq;
            out << "\n";
        };
        printDevice("Mouse", settings.flowDevice, resolveConfiguredFlowDevice(settings));
        printDevice("Keyboard", settings.keyboardDevice, resolveConfiguredKeyboardDevice(settings));
        out << "Settings: " << settingsFile << "\n";
        return 0;
    }

    if (mode == "remove" || mode == "clear" || mode == "add" || mode == "set") {
        if (const std::optional<bool> daemonResult = trySendDeviceCommandToDaemon(args, mode, out, err);
            daemonResult.has_value()) {
            return daemonResult.value() ? 0 : 1;
        }

        DeviceCommandResult result = handleDeviceSettingsCommand(args, {}, out, err);
        out << result.reply;
        out.flush();
        return startsWith(result.reply, "ok") ? 0 : 1;
    }

    err << "unknown device command: " << mode << "\n";
    return 2;
}

}
