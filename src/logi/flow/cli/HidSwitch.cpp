#include "logi/flow/cli/HidSwitch.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/CliUsage.hpp"
#include "logi/flow/cli/HidppIo.hpp"
#include "logi/flow/cli/LocalControlClient.hpp"
#include "logi/flow/cli/SocketUtil.hpp"

#include <fcntl.h>
#include <linux/hidraw.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string_view>
#include <system_error>

namespace logi::flow::cli {

constexpr std::uint16_t kHidppVendorLogitech = 0x046d;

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
    std::error_code ec;
    if (!std::filesystem::exists(base, ec) || ec)
        return devices;
    for (std::filesystem::directory_iterator it(base, ec), end; !ec && it != end; it.increment(ec)) {
        const auto& entry = *it;
        std::error_code entryEc;
        if (!entry.is_directory(entryEc) || entryEc)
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
        std::error_code inputEc;
        if (std::filesystem::exists(inputDir, inputEc) && !inputEc) {
            for (std::filesystem::directory_iterator iit(inputDir, inputEc), iend; !inputEc && iit != iend;
                 iit.increment(inputEc)) {
                const auto& inputEntry = *iit;
                std::error_code subEc;
                if (!inputEntry.is_directory(subEc) || subEc)
                    continue;
                const std::string inputName = inputEntry.path().filename().string();
                if (!startsWith(inputName, "input"))
                    continue;
                info.hasInputKeys =
                    info.hasInputKeys ||
                    capabilityBitmapNonZero(readSmallFileTrimmed((inputEntry.path() / "capabilities/key").string()));
                info.hasRelativeAxes =
                    info.hasRelativeAxes ||
                    capabilityBitmapNonZero(readSmallFileTrimmed((inputEntry.path() / "capabilities/rel").string()));
                info.hasAbsoluteAxes =
                    info.hasAbsoluteAxes ||
                    capabilityBitmapNonZero(readSmallFileTrimmed((inputEntry.path() / "capabilities/abs").string()));
            }
        }
        info.isLogitech = info.vendorId == kHidppVendorLogitech;
        devices.push_back(std::move(info));
    }
    std::ranges::sort(devices, {}, &HidRawDeviceInfo::path);
    return devices;
}

UniqueFd openHidraw(const std::string& path, std::ostream* err = nullptr) {
    UniqueFd fd(open(path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC));
    if (!fd && err) {
        const auto error = errno;
        *err << "hid path=" << path << " stage=device-open result=open-failed errno=" << error
             << " message=" << std::error_code(error, std::generic_category()).message() << '\n';
    }
    return fd;
}

namespace {

void writeHidListJson(const std::vector<HidRawDeviceInfo>& devices, const std::vector<HidppSwitchTarget>& targets,
                      std::ostream& out) {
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
            << ",\"requestedDeviceIndex\":" << static_cast<int>(t.requestedDeviceIndex)
            << ",\"responseDeviceIndex\":" << static_cast<int>(t.responseDeviceIndex)
            << ",\"changeHostFeatureIndex\":" << static_cast<int>(t.changeHostFeatureIndex)
            << ",\"numHosts\":" << t.hostInfo.numHosts << ",\"currentHost\":"
            << (t.hostInfo.currentHost.has_value() ? std::to_string(t.hostInfo.currentHost.value()) : "null")
            << ",\"flags\":" << t.hostInfo.flags << ",\"rawHostInfo\":" << jq(bytesToHex(t.hostInfo.response)) << "}"
            << (i + 1 == targets.size() ? "" : ",") << "\n";
    }
    out << "  ]\n}\n";
}

void writeHidListText(const std::vector<HidRawDeviceInfo>& devices, const std::vector<HidppSwitchTarget>& targets,
                      std::ostream& out) {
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
            << " requestDeviceIdx=" << static_cast<int>(t.requestedDeviceIndex)
            << " responseDeviceIdx=" << static_cast<int>(t.responseDeviceIndex)
            << " featureIdx=" << static_cast<int>(t.changeHostFeatureIndex);
        if (t.hostInfo.valid)
            out << " hosts=" << t.hostInfo.numHosts << " current="
                << (t.hostInfo.currentHost.has_value() ? std::to_string(t.hostInfo.currentHost.value()) : "?")
                << " flags=" << t.hostInfo.flags;
        else
            out << " hostInfo=unavailable";
        out << "\n";
    }
}

struct ParsedSwitchHost {
    int hostIndex = 0;
    bool inferredFromDaemon = false;
};

std::optional<ParsedSwitchHost> parseSwitchHostIndex(const Args& args, std::ostream& err) {
    const std::string channelValue = argValue(args, "--channel");
    std::string hostValue = argValue(args, "--host-index");
    if (hostValue.empty())
        hostValue = argValue(args, "--host");
    if (!channelValue.empty()) {
        const auto v = parseInt(channelValue);
        if (!v || *v <= 0 || *v > 256) {
            err << "invalid --channel; use 1..3 for Easy-Switch slots\n";
            return std::nullopt;
        }
        return ParsedSwitchHost{.hostIndex = *v - 1, .inferredFromDaemon = false};
    }
    if (!hostValue.empty()) {
        const auto v = parseInt(hostValue);
        if (!v || *v < 0 || *v > 255) {
            err << "invalid --host-index; use raw HID++ host index 0..255\n";
            return std::nullopt;
        }
        return ParsedSwitchHost{.hostIndex = *v, .inferredFromDaemon = false};
    }
    const auto channel = inferHidSwitchChannelFromDaemon(args, err);
    if (!channel.has_value()) {
        err << "hid-switch could not infer peerChannel from daemon status; wait for a connected daemon or pass "
               "--channel 1..3 / --host-index N\n";
        return std::nullopt;
    }
    const int easySwitchChannel = std::min(3, *channel + 1);
    return ParsedSwitchHost{.hostIndex = easySwitchChannel - 1, .inferredFromDaemon = true};
}

int executeDirectHidSwitch(const Args& args, const std::string& pathValue, const std::string& deviceIdxValue,
                           const std::string& featureIdxValue, const ParsedSwitchHost& host, int timeoutMs,
                           std::ostream& out, std::ostream& err) {
    const auto dev = parseInt(deviceIdxValue);
    const auto feat = parseInt(featureIdxValue);
    if (!dev || *dev < 0 || *dev > 255) {
        err << "invalid --device-idx\n";
        return 2;
    }
    if (!feat || *feat <= 0 || *feat > 255) {
        err << "invalid --feature-idx\n";
        return 2;
    }
    out << "target path=" << pathValue << " deviceIdx=" << *dev << " featureIdx=" << *feat
        << " -> hostIndex=" << host.hostIndex << " channel=" << (host.hostIndex + 1) << " direct=1"
        << (host.inferredFromDaemon ? " inferred=daemon" : "") << "\n";
    if (hasArg(args, "--dry-run"))
        return 0;
    UniqueFd fd = openHidraw(pathValue, &err);
    if (!fd)
        return 1;
    Bytes response;
    std::string diagnostic;
    const bool switched =
        setHidppCurrentHost(fd.get(), static_cast<std::uint8_t>(*dev), static_cast<std::uint8_t>(*feat),
                            static_cast<std::uint8_t>(host.hostIndex), timeoutMs, &response, &diagnostic);
    out << (switched ? "ok" : "error") << " setCurrentHost result=" << diagnostic
        << " response=" << bytesToHex(response) << " destinationConfirmed=0\n";
    return switched ? 0 : 1;
}

struct SelectedHidTarget {
    std::optional<int> index;
    int exitCode = 0;
};

SelectedHidTarget selectHidSwitchTargetIndex(const Args& args, const std::vector<HidppSwitchTarget>& targets,
                                             const std::string& pathValue, std::ostream& err) {
    const std::string indexValue = argValue(args, "--index");
    if (!indexValue.empty()) {
        const auto idx = parseInt(indexValue);
        if (!idx || *idx < 0 || static_cast<std::size_t>(*idx) >= targets.size()) {
            err << "invalid --index; run hid-list first\n";
            return {std::nullopt, 2};
        }
        return {idx, 0};
    }
    if (!pathValue.empty()) {
        std::optional<int> selectedIndex;
        for (std::size_t i = 0; i < targets.size(); ++i) {
            if (targets[i].device.path != pathValue)
                continue;
            if (selectedIndex.has_value()) {
                err << "multiple HID++ targets found for " << pathValue
                    << "; pass --index or direct --device-idx/--feature-idx\n";
                return {std::nullopt, 2};
            }
            selectedIndex = static_cast<int>(i);
        }
        if (!selectedIndex.has_value()) {
            err << "no HID++ ChangeHost target found for " << pathValue << "\n";
            return {std::nullopt, 1};
        }
        return {selectedIndex, 0};
    }
    if (targets.size() == 1)
        return {0, 0};

    std::optional<int> directDeviceIndex;
    for (std::size_t i = 0; i < targets.size(); ++i) {
        if (containsCi(targets[i].device.hidName, "Receiver"))
            continue;
        if (directDeviceIndex.has_value()) {
            directDeviceIndex.reset();
            break;
        }
        directDeviceIndex = static_cast<int>(i);
    }
    if (directDeviceIndex.has_value())
        return {directDeviceIndex, 0};
    err << "multiple HID++ targets found; pass --device /dev/hidrawN or --index N from hid-list\n";
    return {std::nullopt, 2};
}

}  // namespace

int commandHidList(const Args& args, std::ostream& out, std::ostream& err) {
    const std::string timeoutValue = argValue(args, "--timeout-ms");
    int timeoutMs = 500;
    if (!timeoutValue.empty()) {
        const auto v = parseInt(timeoutValue);
        if (!v || *v <= 0) {
            err << "invalid --timeout-ms\n";
            return 2;
        }
        timeoutMs = *v;
    }
    const auto devices = enumerateHidrawDevices();
    const auto targets = discoverHidppSwitchTargets(timeoutMs, &err);
    if (hasArg(args, "--json"))
        writeHidListJson(devices, targets, out);
    else
        writeHidListText(devices, targets, out);
    return 0;
}

HidSwitchResult switchDiscoveredHidToHostIndex(std::uint32_t hostIndex, std::optional<int> selectedIndex, int timeoutMs,
                                               bool dryRun, std::ostream* err, const std::string& onlyPath,
                                               HidppDiscoveryCache* cache) {
    HidSwitchResult result;
    if (hostIndex > 255) {
        result.message = "invalid HID++ host index " + std::to_string(hostIndex);
        return result;
    }
    if (timeoutMs <= 0)
        timeoutMs = 1000;
    const std::uint32_t channel = hostIndex + 1;
    // A cached discovery represents only an unambiguous index-zero selection.
    if (cache && selectedIndex && *selectedIndex != 0)
        cache->target.reset();
    const auto targets =
        discoverHidppSwitchTargets(timeoutMs, err, onlyPath, (!selectedIndex || *selectedIndex == 0) ? cache : nullptr);
    if (targets.empty()) {
        result.message =
            onlyPath.empty() ? kNoHidChangeHostTargetsMessage : "no HID++ ChangeHost target found for " + onlyPath;
        return result;
    }
    if (selectedIndex.has_value() &&
        (selectedIndex.value() < 0 || static_cast<std::size_t>(*selectedIndex) >= targets.size())) {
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
    const auto& target = targets[static_cast<std::size_t>(selectedIndex.value())];
    std::string prefix =
        "hid target index=" + std::to_string(selectedIndex.value()) + " path=" + target.device.path +
        " name=" + target.device.hidName + " responseDeviceIdx=" + std::to_string(target.responseDeviceIndex) +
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
        if (cache)
            cache->target.reset();
        result.message = prefix + " open failed";
        return result;
    }
    Bytes response;
    std::string diagnostic;
    bool switched = setHidppCurrentHost(fd.get(), target.responseDeviceIndex, target.changeHostFeatureIndex,
                                        static_cast<std::uint8_t>(hostIndex), timeoutMs, &response, &diagnostic);
    result.ok = switched;
    if (!switched && cache)
        cache->target.reset();
    result.message = prefix + " stage=change-host result=" + diagnostic + " response=" + bytesToHex(response) +
                     " destinationConfirmed=0";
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
    const int hostIndex = static_cast<int>(channel) - 1;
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
            << " responseDeviceIdx=" << static_cast<int>(target.responseDeviceIndex)
            << " featureIdx=" << static_cast<int>(target.changeHostFeatureIndex) << " current="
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
        std::string diagnostic;
        const bool switched =
            setHidppCurrentHost(fd.get(), target.responseDeviceIndex, target.changeHostFeatureIndex,
                                static_cast<std::uint8_t>(hostIndex), timeoutMs, &response, &diagnostic);
        allOk = allOk && switched;
        msg << " " << (switched ? "ok" : "error") << " stage=change-host result=" << diagnostic
            << " response=" << bytesToHex(response) << " destinationConfirmed=0";
    }
    result.ok = dryRun || allOk;
    result.message = msg.str();
    return result;
}

std::optional<int> inferFlowChannelFromHidDevice(const std::string& path, int timeoutMs, std::ostream* err,
                                                 std::string* message, HidppDiscoveryCache* cache) {
    if (timeoutMs <= 0)
        timeoutMs = 1000;
    const auto targets = discoverHidppSwitchTargets(timeoutMs, err, path, cache);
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

    LocalControlClient client(host, port, {.connectMs = 1000, .writeMs = 1000, .readMs = 1000}, err);
    const auto exchange = client.exchange("status\n");
    if (!exchange.complete())
        return std::nullopt;

    for (const std::string& token : splitWhitespace(exchange.response)) {
        constexpr std::string_view prefix = "peerChannel=";
        if (!startsWith(token, prefix))
            continue;
        const std::string value = token.substr(prefix.size());
        if (value == "unknown")
            return std::nullopt;
        auto parsed = parseInt(value);
        if (parsed && *parsed >= 0 && *parsed <= 256)
            return parsed;
        return std::nullopt;
    }
    return std::nullopt;
}

int commandHidSwitch(const Args& args, std::ostream& out, std::ostream& err) {
    const auto host = parseSwitchHostIndex(args, err);
    if (!host)
        return 2;
    const std::string pathValue =
        !argValue(args, "--device").empty() ? argValue(args, "--device") : argValue(args, "--path");
    const std::string deviceIdxValue = argValue(args, "--device-idx");
    const std::string featureIdxValue = argValue(args, "--feature-idx");
    const bool directMode = !pathValue.empty() && !deviceIdxValue.empty() && !featureIdxValue.empty();
    const std::string timeoutValue = argValue(args, "--timeout-ms");
    int timeoutMs = timeoutValue.empty() ? ((directMode || !pathValue.empty()) ? 100 : 1000) : 0;
    if (!timeoutValue.empty()) {
        const auto v = parseInt(timeoutValue);
        if (!v || *v <= 0) {
            err << "invalid --timeout-ms\n";
            return 2;
        }
        timeoutMs = *v;
    }
    if (directMode)
        return executeDirectHidSwitch(args, pathValue, deviceIdxValue, featureIdxValue, *host, timeoutMs, out, err);

    const auto targets = discoverHidppSwitchTargets(timeoutMs, &err, pathValue);
    if (targets.empty()) {
        err << kNoHidChangeHostTargetsMessage << "\n";
        return 1;
    }
    const auto selected = selectHidSwitchTargetIndex(args, targets, pathValue, err);
    if (!selected.index)
        return selected.exitCode;
    const auto& target = targets[static_cast<std::size_t>(*selected.index)];
    out << "target index=" << *selected.index << " path=" << target.device.path << " name=" << target.device.hidName
        << " requestDeviceIdx=" << static_cast<int>(target.requestedDeviceIndex)
        << " responseDeviceIdx=" << static_cast<int>(target.responseDeviceIndex)
        << " featureIdx=" << static_cast<int>(target.changeHostFeatureIndex) << " current="
        << (target.hostInfo.currentHost.has_value() ? std::to_string(target.hostInfo.currentHost.value()) : "?")
        << " -> hostIndex=" << host->hostIndex << " channel=" << (host->hostIndex + 1) << " direct=0"
        << (host->inferredFromDaemon ? " inferred=daemon" : "") << "\n";
    if (hasArg(args, "--dry-run"))
        return 0;
    UniqueFd fd = openHidraw(target.device.path, &err);
    if (!fd)
        return 1;
    Bytes response;
    std::string diagnostic;
    const bool switched =
        setHidppCurrentHost(fd.get(), target.responseDeviceIndex, target.changeHostFeatureIndex,
                            static_cast<std::uint8_t>(host->hostIndex), timeoutMs, &response, &diagnostic);
    out << (switched ? "ok" : "error") << " setCurrentHost result=" << diagnostic
        << " response=" << bytesToHex(response) << " destinationConfirmed=0\n";
    return switched ? 0 : 1;
}

}  // namespace logi::flow::cli
