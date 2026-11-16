
#include "logi/flow/cli/HIDHostSwitcher.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/HidSwitch.hpp"  // enumerateHidrawDevices, switchDiscoveredHidToHostIndex, HidSwitchResult
#include "logi/flow/cli/SocketUtil.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <sstream>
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
      lastHidSwitchAt(logi::flow::cli::Clock::now() - std::chrono::milliseconds(dedupeMs)) {
    // Resolve configured devices by uniq at startup so the async
    // switch path doesn't have to enumerate /dev/hidraw* on every
    // host-switch event.  The /dev/hidrawN numbers shift across
    // reboots but the uniq string is stable per physical device.
    resolveDevicePaths();
    hadConfiguredMouse = daemonSettings.flowDevice.has_value();
    allowFallback = !daemonSettings.flowDevice && !daemonSettings.keyboardDevice;
    worker = std::thread([this] { runWorker(); });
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
                                                       bool switchToPeerSlot, HidSwitchPolicy policy) {
    if (innerPayload.size() < 4) {
        out << prefix << " SetCurrentHost malformed\n";
        return;
    }
    const std::uint32_t remoteFlowChannel = readU32BeAt(innerPayload, 0);
    switchLocalHidToFlowChannel(remoteFlowChannel, prefix, switchToPeerSlot, policy);
}

void HIDHostSwitcher::switchLocalHidToFlowChannel(std::uint32_t remoteFlowChannel, const char* prefix,
                                                  bool switchToPeerSlot, HidSwitchPolicy policy) {
    queueAsyncHidSwitch(remoteFlowChannel, prefix, switchToPeerSlot, policy);
}

void HIDHostSwitcher::resetDedupState() {
    std::lock_guard lock(workMutex);
    resetDedupStateLocked();
}

void HIDHostSwitcher::resetDedupStateLocked() {
    lastHidSwitchTarget.reset();
    lastHidSwitchOrigin.reset();
    lastHidSwitchAt = logi::flow::cli::Clock::now() - std::chrono::milliseconds(dedupeMs);
}

void HIDHostSwitcher::resetPeerDedupState(const std::string& peerId, std::uint64_t connection) {
    std::lock_guard lock(workMutex);
    if (lastHidSwitchOrigin == SwitchOrigin{peerId, connection})
        resetDedupStateLocked();
}

void HIDHostSwitcher::cancelPeerSwitches(const std::string& peerId, std::uint64_t connection) {
    std::lock_guard lock(workMutex);
    const SwitchOrigin origin{peerId, connection};
    // A superseded active job already has an obsolete generation. Invalidate
    // only the latest origin, not a newer pending/active job for another peer.
    if (currentGenerationOrigin == origin) {
        ++switchGeneration;
        pendingJob.reset();
        currentGenerationOrigin.reset();
    }
    if (lastHidSwitchOrigin == origin)
        resetDedupStateLocked();
}

void HIDHostSwitcher::switchForPeer(const HidPeerTarget& target, std::uint32_t remoteFlowChannel,
                                    const char* prefix, bool toPeer, HidSwitchPolicy policy) {
    // Match the legacy mapping exactly: only the peer's own channel is
    // translated to the local Flow slot on return; unrelated raw values pass
    // through with the same clamp. Keyboard indices are raw, including zero.
    const auto mouseTarget = remoteFlowChannel == target.peerChannel
        ? (toPeer ? std::clamp(target.peerChannel, 0u, 3u)
                  : std::clamp(flowSlotFromLocalChannel(target.localChannel), 0u, 3u))
        : std::clamp(remoteFlowChannel, 0u, 3u);
    queueSwitch(SwitchOrigin{target.peerId, target.connection}, remoteFlowChannel, mouseTarget,
                toPeer ? target.peerKeyboardChannel : target.localKeyboardChannel, prefix, policy);
}

bool HIDHostSwitcher::serviceOwnership(FlowOwnership& ownership, bool canPublish, std::uint32_t localSlot,
                                       int socket, const std::string& localHost, const Bytes& keyId, const Bytes& key,
                                       bool* announced, std::ostream& err) {
    if (announced)
        *announced = false;
    pollOwnership(ownership, localSlot, err);
    if (!canPublish || keyId.empty() || !ownership.pendingLocalClaim())
        return true;
    std::string error;
    const auto claim = ownership.localClaim(localHost);
    const auto frame = lib::makeGlobalSetOwnerFrame(localHost, claim, keyId, key, &error);
    if (frame.empty() || !queueSessionFrame(socket, frame)) {
        err << "local mouse SetOwner send failed: " << error << "\n";
        return false;
    }
    ownership.commitLocalClaim(localHost);
    if (announced)
        *announced = true;
    return true;
}

void HIDHostSwitcher::pollOwnership(FlowOwnership& ownership, std::uint32_t localSlot, std::ostream& err) {
    drainLogs();
    const auto now = Clock::now();
    if (ownerProbe.valid() && ownerProbe.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        const auto observation = ownerProbe.get();
        // A peer owner update/session change wins over an older in-flight probe.
        if (observation.revision == ownership.revision() && observation.configuration == switchGeneration.load())
            ownership.observeMouse(observation.host, localSlot);
    }
    if (!ownerProbe.valid() && now >= nextOwnerProbe) {
        nextOwnerProbe = now + std::chrono::seconds(1);
        auto path = cachedFlowDevicePath;
        if (path.empty() && allowFallback) {
            if (const auto* configured = std::getenv("LOGI_FLOW_DEVICE"))
                path = configured;
        }
        const auto settings = daemonSettings;
        const auto revision = ownership.revision();
        const auto configuration = switchGeneration.load();
        const auto ioMutex = hidIoMutex;
        const auto discoveryCache = ownerDiscoveryCache;
        try {
            ownerProbe = std::async(std::launch::async, [path, settings, revision, configuration, ioMutex, discoveryCache]() {
                OwnerProbe result{std::nullopt, revision, configuration};
                try {
                    auto selectedPath = path;
                    if (const auto resolved = resolveConfiguredFlowDevice(settings)) {
                        if (!looksLikePointerDevice(*resolved))
                            return result;
                        selectedPath = resolved->path;
                    }
                    if (!selectedPath.empty()) {
                        std::lock_guard<std::mutex> lock(*ioMutex);
                        result.host = inferFlowChannelFromHidDevice(selectedPath, 150, nullptr, nullptr,
                                                                    discoveryCache.get());
                    }
                } catch (...) {
                    // Missing/asleep/disconnected mouse is unknown, never peer ownership.
                }
                return result;
            });
        } catch (const std::exception& ex) {
            ownership.observeMouse(std::nullopt, localSlot);
            err << "mouse ownership probe unavailable: " << ex.what() << "\n";
        }
    }
}

void HIDHostSwitcher::resolveDevicePaths() {
    // Resolve at startup; runtime reload uses saved selections immediately
    // and the worker rechecks stable identities before issuing a command.
    cachedFlowDevicePath.clear();
    cachedKeyboardDevicePath.clear();
    if (const auto resolved = resolveConfiguredFlowDevice(daemonSettings); resolved.has_value())
        cachedFlowDevicePath = resolved->path;
    else if (daemonSettings.flowDevice.has_value())
        cachedFlowDevicePath = daemonSettings.flowDevice->path;

    if (const auto resolved = resolveConfiguredKeyboardDevice(daemonSettings); resolved.has_value())
        cachedKeyboardDevicePath = resolved->path;
    else if (daemonSettings.keyboardDevice.has_value())
        cachedKeyboardDevicePath = daemonSettings.keyboardDevice->path;
}

void HIDHostSwitcher::cancelPendingSwitches() {
    std::lock_guard lock(workMutex);
    ++switchGeneration;
    pendingJob.reset();
    currentGenerationOrigin.reset();
    resetDedupStateLocked();
}

void HIDHostSwitcher::refreshDeviceSettings() {
    cancelPendingSwitches();
    // Paths are already resolved by device add/set or startup. Re-resolution is
    // performed by the worker, never by the active tunnel read loop.
    cachedFlowDevicePath = daemonSettings.flowDevice ? daemonSettings.flowDevice->path : std::string{};
    if (daemonSettings.flowDevice)
        hadConfiguredMouse = true;
    if (!hadConfiguredMouse && cachedFlowDevicePath.empty())
        if (const auto* path = std::getenv("LOGI_FLOW_DEVICE"))
            cachedFlowDevicePath = path;
    cachedKeyboardDevicePath = daemonSettings.keyboardDevice ? daemonSettings.keyboardDevice->path : std::string{};
    allowFallback = false; // Removing a device must not start switching all devices.
    nextOwnerProbe = {};
}

void HIDHostSwitcher::setPeerKeyboardChannel(std::uint32_t channel) {
    if (peerKeyboardChannel != channel) {
        cancelPendingSwitches();
        peerKeyboardChannel = channel;
    }
}

void HIDHostSwitcher::setEnabled(bool value) {
    if (enabled != value) {
        cancelPendingSwitches();
        enabled = value;
    }
}

void HIDHostSwitcher::drainLogs() {
    std::vector<std::string> logs;
    { std::lock_guard lock(workMutex); logs.swap(completedLogs); }
    for (const auto& log : logs)
        out << log << '\n';
    if (!logs.empty())
        out.flush();
}

void HIDHostSwitcher::queueAsyncHidSwitch(std::uint32_t remoteFlowChannel, const char* prefix, bool switchToPeerSlot,
                                          HidSwitchPolicy policy) {
    std::uint32_t keyboardTarget = peerKeyboardChannel;
    if (!switchToPeerSlot) {
        keyboardTarget = lib::unsetSettingsKeyboardChannel();
        if (daemonSettings.keyboardDevice && daemonSettings.keyboardDevice->lastKnownFlowChannel &&
            *daemonSettings.keyboardDevice->lastKnownFlowChannel >= 0 &&
            *daemonSettings.keyboardDevice->lastKnownFlowChannel <= 3)
            keyboardTarget = static_cast<std::uint32_t>(*daemonSettings.keyboardDevice->lastKnownFlowChannel);
    }
    queueSwitch(std::nullopt, remoteFlowChannel, hidHostIndexForSetCurrentHost(remoteFlowChannel, switchToPeerSlot),
                keyboardTarget, prefix, policy);
}

void HIDHostSwitcher::queueSwitch(std::optional<SwitchOrigin> origin, std::uint32_t remoteFlowChannel,
                                  std::uint32_t hidHostIndex, std::uint32_t keyboardTarget,
                                  const char* prefix, HidSwitchPolicy policy) {
    drainLogs();
    if (!enabled || !policy.enabled || policy.dryRun) {
        if (enabled && origin)
            cancelPeerSwitches(origin->peerId, origin->connection);
        else
            cancelPendingSwitches();
        out << (prefix ? prefix : "peer") << " local HID switching suppressed"
            << (policy.dryRun ? " (dry-run)" : "") << '\n';
        return;
    }
    std::lock_guard lock(workMutex);
    if (stopping)
        return;
    const auto now = logi::flow::cli::Clock::now();
    if (lastHidSwitchTarget && *lastHidSwitchTarget == hidHostIndex && lastHidSwitchPolicy == policy &&
        lastHidSwitchOrigin == origin && (!origin || lastKeyboardSwitchTarget == keyboardTarget) &&
        logi::flow::cli::elapsedMs(lastHidSwitchAt) < dedupeMs) {
        out << (prefix ? prefix : "peer") << " SetCurrentHost targetFlowChannel=" << remoteFlowChannel
            << " -> hidHostValue=" << hidHostIndex << " easySwitchChannel=" << hidHostIndex
            << " skipped duplicate HID ChangeHost\n";
        return;
    }
    lastHidSwitchTarget = hidHostIndex;
    lastHidSwitchPolicy = policy;
    lastHidSwitchOrigin = origin;
    lastKeyboardSwitchTarget = keyboardTarget;
    lastHidSwitchAt = now;
    const std::string prefixText(prefix ? prefix : "peer");
    out << prefixText << " SetCurrentHost targetFlowChannel=" << remoteFlowChannel
        << " -> hidHostValue=" << hidHostIndex << " easySwitchChannel=" << hidHostIndex
        << " queued async HID ChangeHost\n";
    out.flush();
    currentGenerationOrigin = origin;
    pendingJob = SwitchJob{++switchGeneration, std::move(origin), hidHostIndex, keyboardTarget, prefixText,
                           daemonSettings, cachedFlowDevicePath, cachedKeyboardDevicePath, policy, allowFallback};
    workReady.notify_one();
}

void HIDHostSwitcher::runWorker() {
    // Owned exclusively by this worker. Identity/feature validation in discovery
    // invalidates hints when paths, devices or firmware routing change.
    HidppDiscoveryCache keyboardCache;
    HidppDiscoveryCache mouseCache;
    for (;;) {
        SwitchJob job;
        {
            std::unique_lock lock(workMutex);
            workReady.wait(lock, [&] { return stopping || pendingJob.has_value(); });
            if (stopping)
                return;
            job = std::move(*pendingJob);
            pendingJob.reset();
        }
        try {
            auto record = [&](std::string message) {
                std::lock_guard lock(workMutex);
                if (completedLogs.size() < 32)
                    completedLogs.push_back(std::move(message));
            };
            struct Target {
                std::string path;
                std::uint32_t host;
                const char* role;
                HidppDiscoveryCache* cache;
            };
            std::vector<Target> targets;
            auto add = [&](const std::optional<ConfiguredFlowDevice>& configured, std::string path,
                            std::uint32_t target, bool keyboard) {
                const char* role = keyboard ? "keyboard" : "mouse";
                const auto prefix = job.prefix + " async HID ChangeHost device=" + role + " path=" + path;
                if (target > 3 || path.empty()) {
                    if (configured || !path.empty())
                        record(prefix + (target > 3 ? " result=unknown-host-mapping" : " result=device-unavailable"));
                    return;
                }
                if (configured && !configured->uniq.empty()) {
                    const auto resolved = keyboard ? resolveConfiguredKeyboardDevice(job.settings)
                                                   : resolveConfiguredFlowDevice(job.settings);
                    if (!resolved) {
                        record(prefix + " stage=device-resolution result=device-unavailable");
                        return;
                    }
                    path = resolved->path;
                }
                targets.push_back({std::move(path), target, role, keyboard ? &keyboardCache : &mouseCache});
            };
            add(job.settings.keyboardDevice, job.keyboardPath, job.keyboardTarget, true);
            add(job.settings.flowDevice, job.mousePath, job.mouseTarget, false);
            if (targets.empty() && job.allowFallback) {
                if (const auto* path = std::getenv("LOGI_FLOW_DEVICE"); path && *path)
                    targets.push_back({path, job.mouseTarget, "mouse", &mouseCache});
                else for (const auto& device : enumerateHidrawDevices())
                    if (device.isLogitech && looksLikePointerDevice(device))
                        targets.push_back({device.path, job.mouseTarget, "mouse", &mouseCache});
            }
            for (const auto& [path, target, role, cache] : targets) {
                std::lock_guard ioLock(*hidIoMutex);
                if (job.generation != switchGeneration.load())
                    break;
                std::ostringstream diagnostics;
                const auto started = Clock::now();
                const auto result = switchDiscoveredHidToHostIndex(target, job.policy.index,
                    job.policy.timeoutMs.value_or(perDeviceTimeoutMs), false, &diagnostics, path, cache);
                std::ostringstream log;
                log << job.prefix << " async HID ChangeHost device=" << role << " path=" << path
                    << " -> hidHostValue=" << target << ' ' << (result.ok ? "ok " : "error ") << result.message
                    << " durationMs=" << elapsedMs(started);
                if (!diagnostics.str().empty())
                    log << '\n' << diagnostics.str();
                record(log.str());
            }
        } catch (...) {
            std::lock_guard lock(workMutex);
            if (completedLogs.size() < 32)
                completedLogs.push_back("async HID switch preparation failed");
        }
    }
}

void HIDHostSwitcher::joinPendingThreads() {
    {
        std::lock_guard lock(workMutex);
        stopping = true;
        ++switchGeneration;
        pendingJob.reset();
        currentGenerationOrigin.reset();
    }
    workReady.notify_one();
    if (worker.joinable())
        worker.join();
    if (ownerProbe.valid())
        ownerProbe.wait();
    drainLogs();
}

HIDHostSwitcher::~HIDHostSwitcher() {
    joinPendingThreads();
}

}  // namespace logi::flow::cli
