
#include "logi/flow/cli/HIDHostSwitcher.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/HidSwitch.hpp"  // enumerateHidrawDevices, switchDiscoveredHidToHostIndex, HidSwitchResult

#include <algorithm>
#include <cstdint>
#include <thread>
#include <vector>

namespace logi::flow::cli {

using logi::flow::lib::flowSlotFromLocalChannel;
using logi::flow::lib::readU32BeAt;

HIDHostSwitcher::HIDHostSwitcher(const logi::flow::cli::PersistedPeerState& peerState,
                                 const logi::flow::cli::DaemonSettings& daemonSettings, std::ostream& out,
                                 int perDeviceTimeoutMs, int dedupeMs)
    : peerState(peerState),
      daemonSettings(daemonSettings),
      out(out),
      perDeviceTimeoutMs(perDeviceTimeoutMs),
      dedupeMs(dedupeMs),
      lastHidSwitchAt(logi::flow::cli::Clock::now() - std::chrono::milliseconds(dedupeMs)),
      asyncLog(std::make_shared<AsyncLogState>(out)) {
    // Resolve configured devices by uniq at startup so the async
    // switch path doesn't have to enumerate /dev/hidraw* on every
    // host-switch event.  The /dev/hidrawN numbers shift across
    // reboots but the uniq string is stable per physical device.
    resolveDevicePaths();
}

std::uint32_t HIDHostSwitcher::hidHostIndexForSetCurrentHost(std::uint32_t remoteFlowChannel,
                                                             bool switchToPeerSlot) const {
    // Flow protocol channel values are already the HID++ ChangeHost values
    // observed for the daemon path: this Linux host may be channel 0, while
    // captured Windows peers commonly use channel 1 or 2.
    if (peerState.valid && remoteFlowChannel == peerState.peerChannel) {
        if (!switchToPeerSlot)
            return std::clamp(flowSlotFromLocalChannel(peerState.localChannel), 0u, 3u);
        return std::clamp(peerState.peerChannel, 0u, 3u);
    }
    return std::clamp(remoteFlowChannel, 0u, 3u);
}

void HIDHostSwitcher::switchLocalHidFromSetCurrentHost(const std::string& innerPayload, const char* prefix,
                                                       bool switchToPeerSlot) {
    if (innerPayload.size() < 4) {
        out << prefix << " SetCurrentHost malformed\n";
        return;
    }
    const std::uint32_t remoteFlowChannel = readU32BeAt(innerPayload, 0);
    switchLocalHidToFlowChannel(remoteFlowChannel, prefix, switchToPeerSlot);
}

void HIDHostSwitcher::switchLocalHidToFlowChannel(std::uint32_t remoteFlowChannel, const char* prefix,
                                                  bool switchToPeerSlot) {
    queueAsyncHidSwitch(remoteFlowChannel, prefix, switchToPeerSlot);
}

void HIDHostSwitcher::resetDedupState() {
    lastHidSwitchTarget.reset();
    lastHidSwitchAt = logi::flow::cli::Clock::now() - std::chrono::milliseconds(dedupeMs);
}

void HIDHostSwitcher::resolveDevicePaths() {
    // Resolve by uniq first (stable across reboots), then fall back
    // to the stored path.  The result is cached for the lifetime of
    // the switcher so the async worker threads can fire immediately.
    if (const auto resolved = resolveConfiguredFlowDevice(daemonSettings); resolved.has_value())
        cachedFlowDevicePath = resolved->path;
    else if (daemonSettings.flowDevice.has_value())
        cachedFlowDevicePath = daemonSettings.flowDevice->path;

    if (const auto resolved = resolveConfiguredKeyboardDevice(daemonSettings); resolved.has_value())
        cachedKeyboardDevicePath = resolved->path;
    else if (daemonSettings.keyboardDevice.has_value())
        cachedKeyboardDevicePath = daemonSettings.keyboardDevice->path;
}

std::vector<std::string> HIDHostSwitcher::preferredDevicePaths() const {
    std::vector<std::string> paths;
    if (!cachedKeyboardDevicePath.empty())
        paths.push_back(cachedKeyboardDevicePath);
    if (!cachedFlowDevicePath.empty()) {
        if (std::find(paths.begin(), paths.end(), cachedFlowDevicePath) == paths.end())
            paths.push_back(cachedFlowDevicePath);
    }
    return paths;
}

void HIDHostSwitcher::queueAsyncHidSwitch(std::uint32_t remoteFlowChannel, const char* prefix, bool switchToPeerSlot) {
    const std::uint32_t hidHostIndex = hidHostIndexForSetCurrentHost(remoteFlowChannel, switchToPeerSlot);
    const std::uint32_t easySwitchChannel = hidHostIndex;
    const auto now = logi::flow::cli::Clock::now();
    if (lastHidSwitchTarget && *lastHidSwitchTarget == hidHostIndex &&
        logi::flow::cli::elapsedMs(lastHidSwitchAt) < dedupeMs) {
        out << (prefix ? prefix : "peer") << " SetCurrentHost targetFlowChannel=" << remoteFlowChannel
            << " -> hidHostValue=" << hidHostIndex << " easySwitchChannel=" << easySwitchChannel
            << " skipped duplicate HID ChangeHost\n";
        return;
    }
    lastHidSwitchTarget = hidHostIndex;
    lastHidSwitchAt = now;
    const std::string prefixText(prefix ? prefix : "peer");
    out << prefixText << " SetCurrentHost targetFlowChannel=" << remoteFlowChannel
        << " -> hidHostValue=" << hidHostIndex << " easySwitchChannel=" << easySwitchChannel
        << " queued async HID ChangeHost\n";
    out.flush();
    const int timeoutMs = perDeviceTimeoutMs;
    auto logState = asyncLog;
    const std::vector<std::string> configuredPaths = preferredDevicePaths();

    // Spawn a managed thread (not detached) so it can be joined before
    // the switcher is destroyed, preventing use-after-free of the
    // captured ostream& in AsyncLogState.
    std::thread worker(
        [hidHostIndex, easySwitchChannel, remoteFlowChannel, prefixText, timeoutMs, logState, configuredPaths, this]() {
            if (shuttingDown.load())
                return;
            std::vector<std::string> paths = configuredPaths;
            if (paths.empty()) {
                std::vector<std::string> receiverFallback;
                for (const auto& device : logi::flow::cli::enumerateHidrawDevices()) {
                    if (!device.isLogitech)
                        continue;
                    if (logi::flow::cli::containsCi(device.hidName, "Receiver"))
                        receiverFallback.push_back(device.path);
                    else
                        paths.push_back(device.path);
                }
                if (paths.empty())
                    paths = receiverFallback;
            }
            if (paths.empty()) {
                std::lock_guard<std::mutex> lock(logState->mutex);
                logState->out << prefixText << " async HID ChangeHost targetFlowChannel=" << remoteFlowChannel
                              << " -> hidHostValue=" << hidHostIndex << " easySwitchChannel=" << easySwitchChannel
                              << " error no Logitech HID paths found\n";
                logState->out.flush();
                return;
            }

            std::vector<std::thread> workers;
            workers.reserve(paths.size());
            for (const auto& path : paths) {
                workers.emplace_back(
                    [hidHostIndex, easySwitchChannel, remoteFlowChannel, prefixText, path, timeoutMs, logState]() {
                        logi::flow::cli::HidSwitchResult hid = logi::flow::cli::switchDiscoveredHidToHostIndex(
                            hidHostIndex, std::nullopt, timeoutMs, false, nullptr, path);
                        std::lock_guard<std::mutex> lock(logState->mutex);
                        logState->out << prefixText << " async HID ChangeHost targetFlowChannel=" << remoteFlowChannel
                                      << " path=" << path << " -> hidHostValue=" << hidHostIndex
                                      << " easySwitchChannel=" << easySwitchChannel << " "
                                      << (hid.ok ? "ok " : "error ") << hid.message << "\n";
                        logState->out.flush();
                    });
            }
            for (auto& w : workers)
                w.join();
        });

    std::lock_guard<std::mutex> lock(threadsMutex);
    pendingThreads.push_back(std::move(worker));
}

void HIDHostSwitcher::joinPendingThreads() {
    shuttingDown.store(true);
    std::lock_guard<std::mutex> lock(threadsMutex);
    for (auto& t : pendingThreads) {
        if (t.joinable())
            t.join();
    }
    pendingThreads.clear();
}

HIDHostSwitcher::~HIDHostSwitcher() {
    joinPendingThreads();
}

}  // namespace logi::flow::cli
