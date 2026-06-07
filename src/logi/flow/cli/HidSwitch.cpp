#include "logi/flow/cli/HidSwitch.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/CliUsage.hpp"
#include "logi/flow/cli/SocketUtil.hpp"

#include <fcntl.h>
#include <linux/hidraw.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <array>
#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string_view>

namespace logi::flow::cli {

constexpr std::uint8_t kHidppReportShort = 0x10;
constexpr std::uint8_t kHidppReportLong = 0x11;
constexpr std::uint8_t kHidppDeviceReceiver = 0xff;
constexpr std::uint16_t kHidppVendorLogitech = 0x046d;
constexpr std::uint16_t kHidppFeatureChangeHost = 0x1814;
constexpr std::uint8_t kHidppSoftwareId = 0x08;

const std::string kNoHidChangeHostTargetsMessage =
    "no online HID++ ChangeHost-capable devices found; paired Logitech devices may currently be offline or switched to "
    "another Easy-Switch channel. Switch the keyboard/mouse to this Linux receiver first, or use control switch "
    "--flow-only for Flow-only switching";

Bytes readSmallFileTrimmed(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f)
        return {};
    std::ostringstream ss;
    ss << f.rdbuf();
    return trim(ss.str());
}

std::string ueventValue(const std::string& uevent, const std::string& key) {
    std::istringstream is(uevent);
    std::string prefix = key + "=";
    for (std::string line; std::getline(is, line);)
        if (startsWith(line, prefix))
            return trim(line.substr(prefix.size()));
    return {};
}

std::optional<std::uint16_t> parseHexU16(std::string_view value) {
    std::uint32_t parsed = 0;
    const auto* first = value.data();
    const auto* last = value.data() + value.size();
    const auto result = std::from_chars(first, last, parsed, 16);
    if (result.ec != std::errc{} || result.ptr != last || parsed > 0xffffu)
        return std::nullopt;
    return static_cast<std::uint16_t>(parsed);
}

bool capabilityBitmapNonZero(std::string_view value) {
    for (unsigned char ch : value) {
        if (std::isspace(ch))
            continue;
        if (std::isxdigit(ch) && ch != '0')
            return true;
    }
    return false;
}

std::vector<HidRawDeviceInfo> enumerateHidrawDevices() {
    std::vector<HidRawDeviceInfo> devices;
    const std::filesystem::path base("/sys/class/hidraw");
    if (!std::filesystem::exists(base))
        return devices;
    for (const auto& entry : std::filesystem::directory_iterator(base)) {
        if (!entry.is_directory())
            continue;
        HidRawDeviceInfo info;
        info.sysfsName = entry.path().filename().string();
        info.path = "/dev/" + info.sysfsName;
        const auto sysfsDir = entry.path() / "device";
        info.driver = readSmallFileTrimmed((sysfsDir / "driver/module/drivers").string());
        const auto vendor = readSmallFileTrimmed((sysfsDir / "id/vendor").string());
        if (auto parsedVendor = parseHexU16(vendor))
            info.vendorId = *parsedVendor;
        const auto product = readSmallFileTrimmed((sysfsDir / "id/product").string());
        if (auto parsedProduct = parseHexU16(product))
            info.productId = *parsedProduct;
        info.hidName = readSmallFileTrimmed((sysfsDir / "name").string());
        std::ifstream uf((sysfsDir / "uevent").string());
        if (uf) {
            std::ostringstream ss;
            ss << uf.rdbuf();
            const std::string uevent = ss.str();
            const std::string hidId = ueventValue(uevent, "HID_ID");
            std::vector<std::string> parts;
            std::stringstream hs(hidId);
            for (std::string p; std::getline(hs, p, ':');)
                parts.push_back(p);
            if (parts.size() >= 3) {
                if (auto parsedVendor = parseHexU16(parts[1]))
                    info.vendorId = *parsedVendor;
                if (auto parsedProduct = parseHexU16(parts[2]))
                    info.productId = *parsedProduct;
            }
            if (info.hidName.empty())
                info.hidName = ueventValue(uevent, "HID_NAME");
            info.uniq = ueventValue(uevent, "HID_UNIQ");
            if (info.driver.empty())
                info.driver = ueventValue(uevent, "DRIVER");
        }
        const auto inputDir = sysfsDir / "input";
        if (std::filesystem::exists(inputDir)) {
            for (const auto& inputEntry : std::filesystem::directory_iterator(inputDir)) {
                if (!inputEntry.is_directory())
                    continue;
                const std::string inputName = inputEntry.path().filename().string();
                if (!startsWith(inputName, "input"))
                    continue;
                info.hasInputKeys = info.hasInputKeys ||
                                    capabilityBitmapNonZero(readSmallFileTrimmed(
                                        (inputEntry.path() / "capabilities/key").string()));
                info.hasRelativeAxes = info.hasRelativeAxes ||
                                       capabilityBitmapNonZero(readSmallFileTrimmed(
                                           (inputEntry.path() / "capabilities/rel").string()));
                info.hasAbsoluteAxes = info.hasAbsoluteAxes ||
                                       capabilityBitmapNonZero(readSmallFileTrimmed(
                                           (inputEntry.path() / "capabilities/abs").string()));
            }
        }
        info.isLogitech = info.vendorId == kHidppVendorLogitech;
        devices.push_back(std::move(info));
    }
    std::sort(devices.begin(), devices.end(), [](const auto& a, const auto& b) { return a.path < b.path; });
    return devices;
}

bool looksLikePointerDevice(const HidRawDeviceInfo& device) {
    if (containsCi(device.hidName, "Receiver"))
        return false;
    if (device.hasRelativeAxes || device.hasAbsoluteAxes)
        return true;
    return containsCi(device.hidName, "Mouse") || containsCi(device.hidName, "Master") ||
           containsCi(device.hidName, "Trackball") || containsCi(device.hidName, "Touchpad");
}

bool looksLikeKeyboardDevice(const HidRawDeviceInfo& device) {
    if (containsCi(device.hidName, "Receiver"))
        return false;
    if (containsCi(device.hidName, "Keyboard") || containsCi(device.hidName, "Keys"))
        return true;
    if (looksLikePointerDevice(device))
        return false;
    return device.hasInputKeys;
}

UniqueFd openHidraw(const std::string& path, std::ostream* err = nullptr) {
    UniqueFd fd(open(path.c_str(), O_RDWR | O_NONBLOCK));
    if (!fd && err)
        *err << "failed to open " << path << ": " << strerror(errno) << "\n";
    return fd;
}

void drainHidraw(int fd) {
    std::array<unsigned char, 64> buf{};
    for (int i = 0; i < 16; ++i) {
        if (!fdReadable(fd, 0))
            break;
        const ssize_t n = read(fd, buf.data(), buf.size());
        if (n <= 0)
            break;
    }
}

Bytes hidppSendAndReceive(int fd, std::uint8_t deviceIndex, std::uint8_t featureIndex, std::uint8_t function,
                          const Bytes& params, int timeoutMs, std::vector<Bytes>* allResponses = nullptr) {
    if (fd < 0)
        return {};
    drainHidraw(fd);
    std::array<unsigned char, 20> report{};
    report[0] = kHidppReportLong;
    report[1] = deviceIndex;
    report[2] = featureIndex;
    report[3] = (function & 0xf0) | kHidppSoftwareId;
    std::memcpy(report.data() + 4, params.data(), std::min<std::size_t>(params.size(), report.size() - 4));
    if (write(fd, report.data(), report.size()) != static_cast<ssize_t>(report.size()))
        return {};
    const auto start = Clock::now();
    Bytes fallback;
    while (elapsedMs(start) < timeoutMs) {
        const int remaining = std::max(1, timeoutMs - static_cast<int>(elapsedMs(start)));
        if (!fdReadable(fd, remaining))
            break;
        std::array<unsigned char, 64> buf{};
        const ssize_t n = read(fd, buf.data(), buf.size());
        if (n <= 0)
            continue;
        Bytes response(reinterpret_cast<const char*>(buf.data()), static_cast<std::size_t>(n));
        if (allResponses)
            allResponses->push_back(response);
        if (fallback.empty())
            fallback = response;
        const std::uint8_t reportId = u8(response[0]);
        if (response.size() >= 4 && (reportId == kHidppReportLong || reportId == kHidppReportShort)) {
            const std::uint8_t respFeature = u8(response[2]);
            const std::uint8_t respFunction = u8(response[3]) & 0xf0;
            if (respFeature == featureIndex && respFunction == (function & 0xf0))
                return response;
        }
    }
    return fallback;
}

HidppFeatureProbe probeHidppFeature(int fd, std::uint8_t deviceIndex, std::uint16_t featureId, int timeoutMs) {
    HidppFeatureProbe probe;
    probe.requestedDeviceIndex = deviceIndex;
    Bytes params;
    params.push_back(char((featureId >> 8) & 0xff));
    params.push_back(char(featureId & 0xff));
    probe.response = hidppSendAndReceive(fd, deviceIndex, 0x00, 0x00, params, timeoutMs);
    if (probe.response.size() >= 7 && u8(probe.response[0]) == kHidppReportLong && u8(probe.response[2]) == 0x00 &&
        (u8(probe.response[3]) & 0xf0) == 0x00) {
        probe.responseDeviceIndex = u8(probe.response[1]);
        probe.featureIndex = u8(probe.response[4]);
        probe.featureType = u8(probe.response[5]);
        probe.featureVersion = u8(probe.response[6]);
        probe.supported = probe.featureIndex != 0 && probe.featureIndex != 0xff && (probe.featureType & 0x80) == 0;
    }
    return probe;
}

HidppHostInfo getHidppHostInfo(int fd, std::uint8_t deviceIndex, std::uint8_t changeHostFeatureIndex, int timeoutMs) {
    HidppHostInfo info;
    info.response = hidppSendAndReceive(fd, deviceIndex, changeHostFeatureIndex, 0x00, {}, timeoutMs);
    if (info.response.size() >= 7 && u8(info.response[0]) == kHidppReportLong &&
        u8(info.response[2]) == changeHostFeatureIndex && (u8(info.response[3]) & 0xf0) == 0x00) {
        info.valid = true;
        info.numHosts = u8(info.response[4]);
        info.currentHost = u8(info.response[5]);
        info.flags = u8(info.response[6]);
    }
    return info;
}

bool setHidppCurrentHost(int fd, std::uint8_t deviceIndex, std::uint8_t changeHostFeatureIndex, std::uint8_t hostIndex,
                         int timeoutMs, Bytes* response) {
    Bytes params(1, char(hostIndex));
    Bytes reply = hidppSendAndReceive(fd, deviceIndex, changeHostFeatureIndex, 0x10, params, timeoutMs);
    if (response)
        *response = reply;
    if (reply.empty())
        return true;
    if (reply.size() >= 4 && u8(reply[2]) == 0x8f)
        return false;
    return reply.size() >= 4 && u8(reply[0]) == kHidppReportLong && u8(reply[2]) == changeHostFeatureIndex &&
           (u8(reply[3]) & 0xf0) == 0x10;
}

std::vector<std::uint8_t> hidppProbeDeviceIndexesFor(const HidRawDeviceInfo& device) {
    std::vector<std::uint8_t> indexes;
    if (!containsCi(device.hidName, "Receiver"))
        indexes.push_back(kHidppDeviceReceiver);
    for (std::uint8_t i = 1; i <= 6; ++i)
        indexes.push_back(i);
    if (containsCi(device.hidName, "Receiver"))
        indexes.push_back(kHidppDeviceReceiver);
    return indexes;
}

std::vector<HidppSwitchTarget> discoverHidppSwitchTargets(int timeoutMs, std::ostream* err,
                                                          const std::string& onlyPath) {
    std::vector<HidppSwitchTarget> targets;
    std::set<std::string> seen;
    for (const auto& device : enumerateHidrawDevices()) {
        if (!device.isLogitech)
            continue;
        if (!onlyPath.empty() && device.path != onlyPath)
            continue;
        UniqueFd fd = openHidraw(device.path, err);
        if (!fd)
            continue;
        const auto probeIndexes = (!onlyPath.empty() && !containsCi(device.hidName, "Receiver"))
                                      ? std::vector<std::uint8_t>{kHidppDeviceReceiver, 1, 2, 3}
                                      : hidppProbeDeviceIndexesFor(device);
        for (std::uint8_t requestedIndex : probeIndexes) {
            const HidppFeatureProbe changeHost =
                probeHidppFeature(fd.get(), requestedIndex, kHidppFeatureChangeHost, timeoutMs);
            if (!changeHost.supported)
                continue;
            const std::string key = device.path + ":" + std::to_string(changeHost.responseDeviceIndex) + ":" +
                                    std::to_string(changeHost.featureIndex);
            if (!seen.insert(key).second)
                continue;
            HidppSwitchTarget target;
            target.device = device;
            target.requestedDeviceIndex = requestedIndex;
            target.responseDeviceIndex = changeHost.responseDeviceIndex;
            target.changeHostFeatureIndex = changeHost.featureIndex;
            target.hostInfo =
                getHidppHostInfo(fd.get(), changeHost.responseDeviceIndex, changeHost.featureIndex, timeoutMs);
            targets.push_back(target);
        }
    }
    return targets;
}

int commandHidList(const Args& args, std::ostream& out, std::ostream& err) {
    const std::string timeoutValue = argValue(args, "--timeout-ms");
    int timeoutMs = 500;
    if (!timeoutValue.empty()) {
        auto v = parseInt(timeoutValue);
        if (!v || *v <= 0) {
            err << "invalid --timeout-ms\n";
            return 2;
        }
        timeoutMs = *v;
    }
    const bool json = hasArg(args, "--json");
    const auto devices = enumerateHidrawDevices();
    const auto targets = discoverHidppSwitchTargets(timeoutMs, &err);
    if (json) {
        out << "{\n  \"devices\": [\n";
        for (std::size_t i = 0; i < devices.size(); ++i) {
            const auto& d = devices[i];
            out << "    {\"path\":" << jq(d.path) << ",\"name\":" << jq(d.hidName)
                << ",\"vendorId\":" << jq(hex4(d.vendorId)) << ",\"productId\":" << jq(hex4(d.productId))
                << ",\"uniq\":" << jq(d.uniq) << ",\"logitech\":" << (d.isLogitech ? "true" : "false") << "}"
                << (i + 1 == devices.size() ? "" : ",") << "\n";
        }
        out << "  ],\n  \"switchTargets\": [\n";
        for (std::size_t i = 0; i < targets.size(); ++i) {
            const auto& t = targets[i];
            out << "    {\"index\":" << i << ",\"path\":" << jq(t.device.path) << ",\"name\":" << jq(t.device.hidName)
                << ",\"requestedDeviceIndex\":" << int(t.requestedDeviceIndex)
                << ",\"responseDeviceIndex\":" << int(t.responseDeviceIndex)
                << ",\"changeHostFeatureIndex\":" << int(t.changeHostFeatureIndex)
                << ",\"numHosts\":" << t.hostInfo.numHosts
                << ",\"currentHost\":"
                << (t.hostInfo.currentHost.has_value() ? std::to_string(t.hostInfo.currentHost.value()) : "null")
                << ",\"flags\":" << t.hostInfo.flags << ",\"rawHostInfo\":" << jq(bytesToHex(t.hostInfo.response))
                << "}" << (i + 1 == targets.size() ? "" : ",") << "\n";
        }
        out << "  ]\n}\n";
        return 0;
    }
    out << "HID raw devices:\n";
    for (const auto& d : devices)
        out << "  " << d.path << " " << hex4(d.vendorId) << ":" << hex4(d.productId) << " " << d.hidName
            << (d.uniq.empty() ? "" : " uniq=" + d.uniq) << (d.isLogitech ? " [logitech]" : "") << "\n";
    out << "\nHID++ ChangeHost targets:\n";
    if (targets.empty())
        out << "  none — paired devices may be offline or switched to another Easy-Switch channel\n";
    for (std::size_t i = 0; i < targets.size(); ++i) {
        const auto& t = targets[i];
        out << "  [" << i << "] " << t.device.path << " " << t.device.hidName
            << " requestDeviceIdx=" << int(t.requestedDeviceIndex)
            << " responseDeviceIdx=" << int(t.responseDeviceIndex) << " featureIdx=" << int(t.changeHostFeatureIndex);
        if (t.hostInfo.valid)
            out << " hosts=" << t.hostInfo.numHosts << " current="
                << (t.hostInfo.currentHost.has_value() ? std::to_string(t.hostInfo.currentHost.value()) : "?")
                << " flags=" << t.hostInfo.flags;
        else
            out << " hostInfo=unavailable";
        out << "\n";
    }
    return 0;
}

HidSwitchResult switchDiscoveredHidToHostIndex(std::uint32_t hostIndex, std::optional<int> selectedIndex, int timeoutMs,
                                               bool dryRun, std::ostream* err, const std::string& onlyPath) {
    HidSwitchResult result;
    if (hostIndex > 255) {
        result.message = "invalid HID++ host index " + std::to_string(hostIndex);
        return result;
    }
    if (timeoutMs <= 0)
        timeoutMs = 1000;
    const std::uint32_t channel = hostIndex + 1;
    const auto targets = discoverHidppSwitchTargets(timeoutMs, err, onlyPath);
    if (targets.empty()) {
        result.message =
            onlyPath.empty() ? kNoHidChangeHostTargetsMessage : "no HID++ ChangeHost target found for " + onlyPath;
        return result;
    }
    if (selectedIndex.has_value() && (selectedIndex.value() < 0 || selectedIndex.value() >= int(targets.size()))) {
        result.message = "invalid hid-index " + std::to_string(selectedIndex.value()) + "; run hid-list first";
        return result;
    }
    if (!selectedIndex.has_value()) {
        if (targets.size() != 1) {
            result.message = "multiple HID++ targets found; pass hid-index=N";
            return result;
        }
        selectedIndex = 0;
    }
    const auto& target = targets[std::size_t(selectedIndex.value())];
    std::string prefix =
        "hid target index=" + std::to_string(selectedIndex.value()) + " path=" + target.device.path + " name=" +
        target.device.hidName + " responseDeviceIdx=" + std::to_string(target.responseDeviceIndex) +
        " featureIdx=" + std::to_string(target.changeHostFeatureIndex) + " current=" +
        (target.hostInfo.currentHost.has_value() ? std::to_string(target.hostInfo.currentHost.value()) : "?") +
        " -> hostIndex=" + std::to_string(hostIndex) + " channel=" + std::to_string(channel);
    if (dryRun) {
        result.ok = true;
        result.message = prefix + " dry-run=1";
        return result;
    }
    UniqueFd fd = openHidraw(target.device.path, err);
    if (!fd) {
        result.message = prefix + " open failed";
        return result;
    }
    Bytes response;
    bool switched = setHidppCurrentHost(fd.get(), target.responseDeviceIndex, target.changeHostFeatureIndex,
                                        static_cast<std::uint8_t>(hostIndex), timeoutMs, &response);
    result.ok = switched;
    result.message = prefix + " setCurrentHost response=" + bytesToHex(response);
    return result;
}

HidSwitchResult switchDiscoveredHidToChannel(std::uint32_t channel, std::optional<int> selectedIndex, int timeoutMs,
                                             bool dryRun, std::ostream* err, const std::string& onlyPath) {
    HidSwitchResult result;
    if (channel == 0 || channel > 256) {
        result.message = "invalid Flow/Easy-Switch channel " + std::to_string(channel);
        return result;
    }
    return switchDiscoveredHidToHostIndex(channel - 1, selectedIndex, timeoutMs, dryRun, err, onlyPath);
}

HidSwitchResult switchAllDiscoveredHidToChannel(std::uint32_t channel, int timeoutMs, bool dryRun, std::ostream* err) {
    HidSwitchResult result;
    if (channel == 0 || channel > 256) {
        result.message = "invalid Flow/Easy-Switch channel " + std::to_string(channel);
        return result;
    }
    if (timeoutMs <= 0)
        timeoutMs = 1000;
    const int hostIndex = int(channel) - 1;
    const auto targets = discoverHidppSwitchTargets(timeoutMs, err);
    if (targets.empty()) {
        result.message = kNoHidChangeHostTargetsMessage;
        return result;
    }

    std::vector<std::size_t> selected;
    for (std::size_t i = 0; i < targets.size(); ++i) {
        if (!containsCi(targets[i].device.hidName, "Receiver"))
            selected.push_back(i);
    }
    if (selected.empty()) {
        for (std::size_t i = 0; i < targets.size(); ++i)
            selected.push_back(i);
    }

    // Prefer keyboard first, mouse last. If moving away from this host, the mouse may
    // disappear immediately after ChangeHost; keeping it last leaves the daemon able
    // to switch the keyboard while it is still local. Preserve discovery order within
    // each bucket instead of sorting through libstdc++'s deprecated temp-buffer path.
    std::vector<std::size_t> nonMouse;
    std::vector<std::size_t> mouse;
    nonMouse.reserve(selected.size());
    mouse.reserve(selected.size());
    for (std::size_t index : selected) {
        const bool isMouse =
            containsCi(targets[index].device.hidName, "Mouse") || containsCi(targets[index].device.hidName, "Master");
        if (isMouse)
            mouse.push_back(index);
        else
            nonMouse.push_back(index);
    }
    selected.clear();
    selected.insert(selected.end(), nonMouse.begin(), nonMouse.end());
    selected.insert(selected.end(), mouse.begin(), mouse.end());

    std::ostringstream msg;
    msg << "hid group targets=" << selected.size() << " -> channel=" << channel << " hostIndex=" << hostIndex;
    bool allOk = true;
    for (std::size_t selectedIndex : selected) {
        const auto& target = targets[selectedIndex];
        msg << "; [" << selectedIndex << "] " << target.device.path << " " << target.device.hidName
            << " responseDeviceIdx=" << int(target.responseDeviceIndex)
            << " featureIdx=" << int(target.changeHostFeatureIndex)
            << " current="
            << (target.hostInfo.currentHost.has_value() ? std::to_string(target.hostInfo.currentHost.value()) : "?");
        if (dryRun) {
            msg << " dry-run=1";
            continue;
        }
        UniqueFd fd = openHidraw(target.device.path, err);
        if (!fd) {
            allOk = false;
            msg << " open failed";
            continue;
        }
        Bytes response;
        const bool switched = setHidppCurrentHost(fd.get(), target.responseDeviceIndex, target.changeHostFeatureIndex,
                                                  static_cast<std::uint8_t>(hostIndex), timeoutMs, &response);
        allOk = allOk && switched;
        msg << " " << (switched ? "ok" : "error") << " response=" << bytesToHex(response);
    }
    result.ok = dryRun || allOk;
    result.message = msg.str();
    return result;
}

std::optional<int> inferFlowChannelFromHidDevice(const std::string& path, int timeoutMs, std::ostream* err,
                                                 std::string* message) {
    if (timeoutMs <= 0)
        timeoutMs = 1000;
    const auto targets = discoverHidppSwitchTargets(timeoutMs, err, path);
    for (const auto& target : targets) {
        if (!target.hostInfo.currentHost.has_value())
            continue;
        const int channel = target.hostInfo.currentHost.value();
        if (channel < 0 || channel > 255)
            continue;
        if (message) {
            *message = "flowDevice=" + target.device.path + " name=" + target.device.hidName +
                       " currentHost=" + std::to_string(target.hostInfo.currentHost.value()) +
                       " -> flowChannel=" + std::to_string(channel);
        }
        return channel;
    }
    if (message) {
        *message = path.empty() ? "no HID++ ChangeHost currentHost available"
                                : "no HID++ ChangeHost currentHost available for " + path;
    }
    return std::nullopt;
}

std::optional<int> inferHidSwitchChannelFromDaemon(const Args& args, std::ostream& err) {
    std::string host = argValue(args, "--control-host");
    if (host.empty())
        host = "127.0.0.1";

    int port = 59900;
    if (const std::string portValue = argValue(args, "--control-port"); !portValue.empty()) {
        auto parsed = parseInt(portValue);
        if (!parsed || *parsed <= 0 || *parsed > 65535) {
            err << "invalid --control-port\n";
            return std::nullopt;
        }
        port = *parsed;
    }

    if (!validIpOrAny(host)) {
        err << "invalid --control-host\n";
        return std::nullopt;
    }

    UniqueFd fd(connectTcp(host, static_cast<std::uint16_t>(port), 1000, err));
    if (!fd)
        return std::nullopt;

    if (!writeAll(fd.get(), "status\n"))
        return std::nullopt;
    Bytes reply;
    std::array<char, 4096> buffer{};
    if (fdReadable(fd.get(), 1000)) {
        const ssize_t n = recv(fd.get(), buffer.data(), buffer.size(), 0);
        if (n > 0)
            reply.assign(buffer.data(), static_cast<std::size_t>(n));
    }

    for (const std::string& token : splitWhitespace(reply)) {
        constexpr std::string_view prefix = "peerChannel=";
        if (!startsWith(token, prefix))
            continue;
        const std::string value = token.substr(prefix.size());
        if (value == "unknown")
            return std::nullopt;
        auto parsed = parseInt(value);
        if (parsed && *parsed > 0 && *parsed <= 256)
            return *parsed;
        return std::nullopt;
    }
    return std::nullopt;
}

int commandHidSwitch(const Args& args, std::ostream& out, std::ostream& err) {
    std::optional<int> hostIndex;
    bool inferredChannel = false;
    const std::string channelValue = argValue(args, "--channel");
    std::string hostValue = argValue(args, "--host-index");
    if (hostValue.empty())
        hostValue = argValue(args, "--host");
    if (!channelValue.empty()) {
        auto v = parseInt(channelValue);
        if (!v || *v <= 0 || *v > 256) {
            err << "invalid --channel; use 1..3 for Easy-Switch slots\n";
            return 2;
        }
        hostIndex = v.value() - 1;
    } else if (!hostValue.empty()) {
        auto v = parseInt(hostValue);
        if (!v || *v < 0 || *v > 255) {
            err << "invalid --host-index; use raw HID++ host index 0..255\n";
            return 2;
        }
        hostIndex = v.value();
    } else {
        auto channel = inferHidSwitchChannelFromDaemon(args, err);
        if (!channel.has_value()) {
            err << "hid-switch could not infer peerChannel from daemon status; wait for a connected daemon or pass "
                   "--channel 1..3 / --host-index N\n";
            return 2;
        }
        const int easySwitchChannel = std::min(3, channel.value() + 1);
        hostIndex = easySwitchChannel - 1;
        inferredChannel = true;
    }
    const std::string pathValue =
        !argValue(args, "--device").empty() ? argValue(args, "--device") : argValue(args, "--path");
    const std::string deviceIdxValue = argValue(args, "--device-idx");
    const std::string featureIdxValue = argValue(args, "--feature-idx");
    const bool directMode = !pathValue.empty() && !deviceIdxValue.empty() && !featureIdxValue.empty();
    const std::string timeoutValue = argValue(args, "--timeout-ms");
    int timeoutMs = timeoutValue.empty() ? ((directMode || !pathValue.empty()) ? 100 : 1000) : 0;
    if (!timeoutValue.empty()) {
        auto v = parseInt(timeoutValue);
        if (!v || *v <= 0) {
            err << "invalid --timeout-ms\n";
            return 2;
        }
        timeoutMs = *v;
    }
    if (directMode) {
        auto dev = parseInt(deviceIdxValue);
        auto feat = parseInt(featureIdxValue);
        if (!dev || *dev < 0 || *dev > 255) {
            err << "invalid --device-idx\n";
            return 2;
        }
        if (!feat || *feat <= 0 || *feat > 255) {
            err << "invalid --feature-idx\n";
            return 2;
        }
        out << "target path=" << pathValue << " deviceIdx=" << *dev << " featureIdx=" << *feat
            << " -> hostIndex=" << hostIndex.value() << " channel=" << (hostIndex.value() + 1) << " direct=1"
            << (inferredChannel ? " inferred=daemon" : "") << "\n";
        if (hasArg(args, "--dry-run"))
            return 0;
        UniqueFd fd = openHidraw(pathValue, &err);
        if (!fd)
            return 1;
        Bytes response;
        bool switched = setHidppCurrentHost(fd.get(), static_cast<std::uint8_t>(*dev), static_cast<std::uint8_t>(*feat),
                                            static_cast<std::uint8_t>(hostIndex.value()), timeoutMs, &response);
        out << (switched ? "ok" : "error") << " setCurrentHost response=" << bytesToHex(response) << "\n";
        return switched ? 0 : 1;
    }
    const auto targets = discoverHidppSwitchTargets(timeoutMs, &err, pathValue);
    if (targets.empty()) {
        err << kNoHidChangeHostTargetsMessage << "\n";
        return 1;
    }
    std::optional<int> selectedIndex;
    const std::string indexValue = argValue(args, "--index");
    if (!indexValue.empty()) {
        auto idx = parseInt(indexValue);
        if (!idx || *idx < 0 || *idx >= int(targets.size())) {
            err << "invalid --index; run hid-list first\n";
            return 2;
        }
        selectedIndex = *idx;
    } else if (!pathValue.empty()) {
        for (std::size_t i = 0; i < targets.size(); ++i) {
            if (targets[i].device.path != pathValue)
                continue;
            if (selectedIndex.has_value()) {
                err << "multiple HID++ targets found for " << pathValue
                    << "; pass --index or direct --device-idx/--feature-idx\n";
                return 2;
            }
            selectedIndex = int(i);
        }
        if (!selectedIndex.has_value()) {
            err << "no HID++ ChangeHost target found for " << pathValue << "\n";
            return 1;
        }
    } else if (targets.size() == 1)
        selectedIndex = 0;
    else {
        std::optional<int> directDeviceIndex;
        for (std::size_t i = 0; i < targets.size(); ++i) {
            if (containsCi(targets[i].device.hidName, "Receiver"))
                continue;
            if (directDeviceIndex.has_value()) {
                directDeviceIndex.reset();
                break;
            }
            directDeviceIndex = int(i);
        }
        if (directDeviceIndex.has_value())
            selectedIndex = directDeviceIndex.value();
        else {
            err << "multiple HID++ targets found; pass --device /dev/hidrawN or --index N from hid-list\n";
            return 2;
        }
    }
    const auto& target = targets[std::size_t(selectedIndex.value())];
    out << "target index=" << selectedIndex.value() << " path=" << target.device.path << " name=" << target.device.hidName
        << " requestDeviceIdx=" << int(target.requestedDeviceIndex)
        << " responseDeviceIdx=" << int(target.responseDeviceIndex)
        << " featureIdx=" << int(target.changeHostFeatureIndex) << " current="
        << (target.hostInfo.currentHost.has_value() ? std::to_string(target.hostInfo.currentHost.value()) : "?")
        << " -> hostIndex=" << hostIndex.value() << " channel=" << (hostIndex.value() + 1) << " direct=0"
        << (inferredChannel ? " inferred=daemon" : "") << "\n";
    if (hasArg(args, "--dry-run"))
        return 0;
    UniqueFd fd = openHidraw(target.device.path, &err);
    if (!fd)
        return 1;
    Bytes response;
    bool switched = setHidppCurrentHost(fd.get(), target.responseDeviceIndex, target.changeHostFeatureIndex,
                                        static_cast<std::uint8_t>(hostIndex.value()), timeoutMs, &response);
    out << (switched ? "ok" : "error") << " setCurrentHost response=" << bytesToHex(response) << "\n";
    return switched ? 0 : 1;
}

}  // namespace logi::flow::cli
