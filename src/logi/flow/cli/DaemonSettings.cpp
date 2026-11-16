#include "logi/flow/cli/DaemonSettings.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/DeviceIdentity.hpp"
#include "logi/flow/cli/SocketUtil.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <fcntl.h>
#include <map>
#include <sstream>
#include <unistd.h>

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
            device.lastKnownFlowChannel = value;
    }
    if (const auto it = values.find(prefix + "ProtocolDeviceId"); it != values.end()) {
        if (const auto id = parseUint32(it->second); id && *id != 0xffffffffU)
            device.protocolDeviceId = id;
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
    if (device.protocolDeviceId)
        out << prefix << "ProtocolDeviceId=" << *device.protocolDeviceId << "\n";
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

    std::ostringstream out;
    if (settings.flowDevice.has_value())
        saveConfiguredDevice(out, "flowDevice", settings.flowDevice.value());
    if (settings.keyboardDevice.has_value())
        saveConfiguredDevice(out, "keyboardDevice", settings.keyboardDevice.value());
    if (!out)
        return false;
    const auto contents = out.str();
    auto temporary = (parent / ("." + std::filesystem::path(path).filename().string() + ".tmp.XXXXXX")).string();
    UniqueFd file(mkostemp(temporary.data(), O_CLOEXEC));
    if (!file)
        return false;
    struct Cleanup {
        const std::string& path;
        ~Cleanup() { static_cast<void>(unlink(path.c_str())); }
    } cleanup{temporary};
    std::size_t written = 0;
    while (written < contents.size()) {
        const auto n = write(file.get(), contents.data() + written,
                             std::min<std::size_t>(contents.size() - written, 65536));
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return false;
        written += static_cast<std::size_t>(n);
    }
    int synced;
    do {
        synced = fsync(file.get());
    } while (synced < 0 && errno == EINTR);
    if (synced < 0 || close(file.release()) != 0)
        return false;
    // As with peer-state snapshots, replacement is atomic but directory
    // durability across power loss is not promised.
    std::filesystem::rename(temporary, path, ec);
    return !ec;
}

bool removeDaemonSettingsFile(const std::string& path) {
    if (path.empty())
        return false;
    std::error_code ec;
    return std::filesystem::remove(path, ec) || !std::filesystem::exists(path, ec);
}

std::optional<HidRawDeviceInfo> resolveConfiguredFlowDevice(const DaemonSettings& settings) {
    if (!settings.flowDevice)
        return std::nullopt;
    return resolveConfiguredDevice(*settings.flowDevice, enumerateHidrawDevices());
}

std::optional<HidRawDeviceInfo> resolveConfiguredKeyboardDevice(const DaemonSettings& settings) {
    if (!settings.keyboardDevice)
        return std::nullopt;
    return resolveConfiguredDevice(*settings.keyboardDevice, enumerateHidrawDevices());
}

}  // namespace logi::flow::cli
