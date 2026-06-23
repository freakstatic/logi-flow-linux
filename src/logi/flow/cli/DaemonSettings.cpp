#include "logi/flow/cli/DaemonSettings.hpp"

#include "logi/flow/cli/CliCommon.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>

namespace logi::flow::cli {

namespace {

std::optional<ConfiguredFlowDevice> loadConfiguredDevice(const std::map<std::string, std::string>& values,
                                                         const std::string& prefix) {
    const auto pathIt = values.find(prefix + "Path");
    if (pathIt == values.end() || pathIt->second.empty())
        return std::nullopt;

    ConfiguredFlowDevice device;
    device.path = pathIt->second;
    if (const auto it = values.find(prefix + "Name"); it != values.end())
        device.hidName = it->second;
    if (const auto it = values.find(prefix + "Uniq"); it != values.end())
        device.uniq = it->second;
    if (const auto it = values.find(prefix + "VendorId"); it != values.end()) {
        if (const auto value = parseInt(it->second); value && *value >= 0 && *value <= 0xffff)
            device.vendorId = static_cast<std::uint16_t>(*value);
    }
    if (const auto it = values.find(prefix + "ProductId"); it != values.end()) {
        if (const auto value = parseInt(it->second); value && *value >= 0 && *value <= 0xffff)
            device.productId = static_cast<std::uint16_t>(*value);
    }
    if (const auto it = values.find(prefix + "LastKnownFlowChannel"); it != values.end()) {
        if (const auto value = parseInt(it->second); value && *value >= 0 && *value <= 255)
            device.lastKnownFlowChannel = *value;
    }
    return device;
}

void saveConfiguredDevice(std::ostream& out, const std::string& prefix, const ConfiguredFlowDevice& device) {
    out << prefix << "Path=" << device.path << "\n"
        << prefix << "Name=" << device.hidName << "\n"
        << prefix << "Uniq=" << device.uniq << "\n"
        << prefix << "VendorId=" << device.vendorId << "\n"
        << prefix << "ProductId=" << device.productId << "\n";
    if (device.lastKnownFlowChannel.has_value())
        out << prefix << "LastKnownFlowChannel=" << device.lastKnownFlowChannel.value() << "\n";
}

std::optional<HidRawDeviceInfo> resolveConfiguredDevice(const std::optional<ConfiguredFlowDevice>& configured) {
    if (!configured.has_value())
        return std::nullopt;

    const ConfiguredFlowDevice& wanted = configured.value();
    const auto devices = enumerateHidrawDevices();

    // Prefer uniq matching first — /dev/hidrawN numbers are not stable
    // across reboots or USB replugs, but the HID uniq string is tied
    // to the physical device and never changes.
    if (!wanted.uniq.empty()) {
        for (const auto& device : devices) {
            if (device.uniq == wanted.uniq)
                return device;
        }
    }
    // Fall back to the stored path if uniq is empty or didn't match.
    for (const auto& device : devices) {
        if (device.path == wanted.path)
            return device;
    }
    return std::nullopt;
}

}  // namespace

std::string defaultDaemonSettingsFilePath() {
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg)
        return std::string(xdg) + "/logi-flow-cli/settings.conf";
    if (const char* home = std::getenv("HOME"); home && *home)
        return std::string(home) + "/.config/logi-flow-cli/settings.conf";
    return ".logi-flow-cli-settings.conf";
}

DaemonSettings loadDaemonSettings(const std::string& path) {
    DaemonSettings settings;
    std::ifstream in(path);
    if (!in)
        return settings;

    std::map<std::string, std::string> values;
    std::string line;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#')
            continue;
        const auto eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        values[line.substr(0, eq)] = line.substr(eq + 1);
    }

    settings.flowDevice = loadConfiguredDevice(values, "flowDevice");
    settings.keyboardDevice = loadConfiguredDevice(values, "keyboardDevice");
    return settings;
}

bool saveDaemonSettings(const std::string& path, const DaemonSettings& settings) {
    if (path.empty())
        return false;

    std::error_code ec;
    const auto parent = std::filesystem::path(path).parent_path();
    if (!parent.empty() && !std::filesystem::create_directories(parent, ec) && ec)
        return false;

    std::ofstream out(path, std::ios::trunc);
    if (!out)
        return false;

    if (settings.flowDevice.has_value())
        saveConfiguredDevice(out, "flowDevice", settings.flowDevice.value());
    if (settings.keyboardDevice.has_value())
        saveConfiguredDevice(out, "keyboardDevice", settings.keyboardDevice.value());
    return bool(out);
}

bool removeDaemonSettingsFile(const std::string& path) {
    if (path.empty())
        return false;
    std::error_code ec;
    return std::filesystem::remove(path, ec) || !std::filesystem::exists(path, ec);
}

std::optional<HidRawDeviceInfo> resolveConfiguredFlowDevice(const DaemonSettings& settings) {
    return resolveConfiguredDevice(settings.flowDevice);
}

std::optional<HidRawDeviceInfo> resolveConfiguredKeyboardDevice(const DaemonSettings& settings) {
    return resolveConfiguredDevice(settings.keyboardDevice);
}

}  // namespace logi::flow::cli
