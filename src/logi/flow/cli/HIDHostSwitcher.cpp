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
    : _peer_state(peerState),
      _daemon_settings(daemonSettings),
      _out(out),
      _per_device_timeout_ms(perDeviceTimeoutMs),
      _dedupe_ms(dedupeMs),
      _last_hid_switch_at(logi::flow::cli::Clock::now() - std::chrono::milliseconds(dedupeMs)) {
    // Resolve configured devices by uniq at startup so the async
    // switch path doesn't have to enumerate /dev/hidraw* on every
    // host-switch event.  The /dev/hidrawN numbers shift across
    // reboots but the uniq string is stable per physical device.
    resolveDevicePaths();
    _had_configured_mouse = _daemon_settings.flowDevice.has_value();
    _allow_fallback = !_daemon_settings.flowDevice && !_daemon_settings.keyboardDevice;
    _worker = std::jthread([this](const std::stop_token& stopToken) { runWorker(stopToken); });
}

std::uint32_t HIDHostSwitcher::hidHostIndexForSetCurrentHost(std::uint32_t remoteFlowChannel,
                                                             bool switchToPeerSlot) const {
    // Flow protocol channel values are already the HID++ ChangeHost values
    // observed for the daemon path: this Linux host may be channel 0, while
    // captured Windows peers commonly use channel 1 or 2.
    if (_peer_state.valid && remoteFlowChannel == _peer_state.peerChannel) {
        if (!switchToPeerSlot)
            return std::clamp(flowSlotFromLocalChannel(_peer_state.localChannel), 0u, 3u);
        return std::clamp(_peer_state.peerChannel, 0u, 3u);
    }
    return std::clamp(remoteFlowChannel, 0u, 3u);
}

void HIDHostSwitcher::switchLocalHidFromSetCurrentHost(const std::string& innerPayload, const char* prefix,
                                                       bool switchToPeerSlot, HidSwitchPolicy policy) {
    if (innerPayload.size() < 4) {
        _out << prefix << " SetCurrentHost malformed\n";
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
    std::lock_guard lock(_work_mutex);
    resetDedupStateLocked();
}

void HIDHostSwitcher::resetDedupStateLocked() {
    _last_hid_switch_target.reset();
    _last_hid_switch_origin.reset();
    _last_hid_switch_at = logi::flow::cli::Clock::now() - std::chrono::milliseconds(_dedupe_ms);
}

void HIDHostSwitcher::resetPeerDedupState(const std::string& peerId, std::uint64_t connection) {
    std::lock_guard lock(_work_mutex);
    if (_last_hid_switch_origin == SwitchOrigin{peerId, connection})
        resetDedupStateLocked();
}

void HIDHostSwitcher::cancelPeerSwitches(const std::string& peerId, std::uint64_t connection) {
    std::lock_guard lock(_work_mutex);
    const SwitchOrigin origin{peerId, connection};
    // A superseded active job already has an obsolete generation. Invalidate
    // only the latest origin, not a newer pending/active job for another peer.
    if (_current_generation_origin == origin) {
        ++_switch_generation;
        _pending_job.reset();
        _current_generation_origin.reset();
    }
    if (_last_hid_switch_origin == origin)
        resetDedupStateLocked();
}

void HIDHostSwitcher::switchForPeer(const HidPeerTarget& target, std::uint32_t remoteFlowChannel, const char* prefix,
                                    bool toPeer, HidSwitchPolicy policy) {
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

int HIDHostSwitcher::ownershipPollMs() const {
    return _owner_probe_in_flight ? 50 : 1000;
}

void HIDHostSwitcher::pollOwnership(FlowOwnership& ownership, std::uint32_t localSlot, std::ostream& err) {
    static_cast<void>(err);
    drainLogs();
    std::optional<OwnerProbe> finished;
    {
        std::lock_guard lock(_work_mutex);
        if (_completed_owner_probe) {
            finished = std::exchange(_completed_owner_probe, std::nullopt);
            _owner_probe_in_flight = false;
        }
    }
    if (finished) {
        // A peer owner update/session change wins over an older in-flight probe.
        if (finished->revision == ownership.revision() && finished->configuration == _switch_generation.load())
            ownership.observeMouse(finished->host, localSlot);
    }
    const auto now = Clock::now();
    if (!_owner_probe_in_flight && now >= _next_owner_probe) {
        _next_owner_probe = now + std::chrono::seconds(1);
        auto path = _cached_flow_device_path;
        if (path.empty() && _allow_fallback) {
            if (const auto* configured = std::getenv("LOGI_FLOW_DEVICE"))
                path = configured;
        }
        std::lock_guard lock(_work_mutex);
        if (!workerStopped() && !_owner_probe_in_flight) {
            _owner_probe_in_flight = true;
            _pending_owner_probe =
                OwnerProbeRequest{std::move(path), _daemon_settings, ownership.revision(), _switch_generation.load()};
            _work_ready.notify_one();
        }
    }
}

void HIDHostSwitcher::resolveDevicePaths() {
    // Resolve at startup; runtime reload uses saved selections immediately
    // and the worker rechecks stable identities before issuing a command.
    _cached_flow_device_path.clear();
    _cached_keyboard_device_path.clear();
    if (const auto resolved = resolveConfiguredFlowDevice(_daemon_settings); resolved.has_value())
        _cached_flow_device_path = resolved->path;
    else if (_daemon_settings.flowDevice.has_value())
        _cached_flow_device_path = _daemon_settings.flowDevice->path;

    if (const auto resolved = resolveConfiguredKeyboardDevice(_daemon_settings); resolved.has_value())
        _cached_keyboard_device_path = resolved->path;
    else if (_daemon_settings.keyboardDevice.has_value())
        _cached_keyboard_device_path = _daemon_settings.keyboardDevice->path;
}

void HIDHostSwitcher::cancelPendingSwitches() {
    std::lock_guard lock(_work_mutex);
    ++_switch_generation;
    _pending_job.reset();
    _current_generation_origin.reset();
    resetDedupStateLocked();
}

void HIDHostSwitcher::refreshDeviceSettings() {
    cancelPendingSwitches();
    // Paths are already resolved by device add/set or startup. Re-resolution is
    // performed by the worker, never by the active tunnel read loop.
    _cached_flow_device_path = _daemon_settings.flowDevice ? _daemon_settings.flowDevice->path : std::string{};
    if (_daemon_settings.flowDevice)
        _had_configured_mouse = true;
    if (!_had_configured_mouse && _cached_flow_device_path.empty())
        if (const auto* path = std::getenv("LOGI_FLOW_DEVICE"))
            _cached_flow_device_path = path;
    _cached_keyboard_device_path =
        _daemon_settings.keyboardDevice ? _daemon_settings.keyboardDevice->path : std::string{};
    _allow_fallback = false;  // Removing a device must not start switching all devices.
    _next_owner_probe = {};
}

void HIDHostSwitcher::setPeerKeyboardChannel(std::uint32_t channel) {
    if (_peer_keyboard_channel != channel) {
        cancelPendingSwitches();
        _peer_keyboard_channel = channel;
    }
}

void HIDHostSwitcher::setEnabled(bool value) {
    if (_enabled != value) {
        cancelPendingSwitches();
        _enabled = value;
    }
}

void HIDHostSwitcher::drainLogs() {
    std::vector<std::string> logs;
    {
        std::lock_guard lock(_work_mutex);
        logs.swap(_completed_logs);
    }
    for (const auto& log : logs)
        _out << log << '\n';
    if (!logs.empty())
        _out.flush();
}

void HIDHostSwitcher::queueAsyncHidSwitch(std::uint32_t remoteFlowChannel, const char* prefix, bool switchToPeerSlot,
                                          HidSwitchPolicy policy) {
    std::uint32_t keyboardTarget = _peer_keyboard_channel;
    if (!switchToPeerSlot) {
        keyboardTarget = lib::unsetSettingsKeyboardChannel();
        if (_daemon_settings.keyboardDevice && _daemon_settings.keyboardDevice->lastKnownFlowChannel &&
            *_daemon_settings.keyboardDevice->lastKnownFlowChannel >= 0 &&
            *_daemon_settings.keyboardDevice->lastKnownFlowChannel <= 3)
            keyboardTarget = static_cast<std::uint32_t>(*_daemon_settings.keyboardDevice->lastKnownFlowChannel);
    }
    queueSwitch(std::nullopt, remoteFlowChannel, hidHostIndexForSetCurrentHost(remoteFlowChannel, switchToPeerSlot),
                keyboardTarget, prefix, policy);
}

void HIDHostSwitcher::queueSwitch(std::optional<SwitchOrigin> origin, std::uint32_t remoteFlowChannel,
                                  std::uint32_t hidHostIndex, std::uint32_t keyboardTarget, const char* prefix,
                                  HidSwitchPolicy policy) {
    drainLogs();
    if (!_enabled || !policy.enabled || policy.dryRun) {
        if (_enabled && origin)
            cancelPeerSwitches(origin->peerId, origin->connection);
        else
            cancelPendingSwitches();
        _out << (prefix ? prefix : "peer") << " local HID switching suppressed" << (policy.dryRun ? " (dry-run)" : "")
             << '\n';
        return;
    }
    std::string statusLine;
    bool flushOutput = false;
    {
        std::lock_guard lock(_work_mutex);
        if (workerStopped())
            return;
        const auto now = logi::flow::cli::Clock::now();
        const std::string prefixText(prefix ? prefix : "peer");
        if (_last_hid_switch_target && *_last_hid_switch_target == hidHostIndex && _last_hid_switch_policy == policy &&
            _last_hid_switch_origin == origin && (!origin || _last_keyboard_switch_target == keyboardTarget) &&
            logi::flow::cli::elapsedMs(_last_hid_switch_at) < _dedupe_ms) {
            std::ostringstream line;
            line << prefixText << " SetCurrentHost targetFlowChannel=" << remoteFlowChannel
                 << " -> hidHostValue=" << hidHostIndex << " easySwitchChannel=" << hidHostIndex
                 << " skipped duplicate HID ChangeHost\n";
            statusLine = line.str();
        } else {
            _last_hid_switch_target = hidHostIndex;
            _last_hid_switch_policy = policy;
            _last_hid_switch_origin = origin;
            _last_keyboard_switch_target = keyboardTarget;
            _last_hid_switch_at = now;
            std::ostringstream line;
            line << prefixText << " SetCurrentHost targetFlowChannel=" << remoteFlowChannel
                 << " -> hidHostValue=" << hidHostIndex << " easySwitchChannel=" << hidHostIndex
                 << " queued async HID ChangeHost\n";
            statusLine = line.str();
            flushOutput = true;
            _current_generation_origin = origin;
            _pending_job = SwitchJob{++_switch_generation,
                                     std::move(origin),
                                     hidHostIndex,
                                     keyboardTarget,
                                     prefixText,
                                     _daemon_settings,
                                     _cached_flow_device_path,
                                     _cached_keyboard_device_path,
                                     policy,
                                     _allow_fallback};
            _work_ready.notify_one();
        }
    }
    if (!statusLine.empty()) {
        _out << statusLine;
        if (flushOutput)
            _out.flush();
    }
}

void HIDHostSwitcher::runWorker(const std::stop_token& stopToken) {
    // Owned exclusively by this worker. Identity/feature validation in discovery
    // invalidates hints when paths, devices or firmware routing change.
    HidppDiscoveryCache keyboardCache;
    HidppDiscoveryCache mouseCache;
    for (;;) {
        std::optional<SwitchJob> jobOpt;
        std::optional<OwnerProbeRequest> probeOpt;
        {
            std::unique_lock lock(_work_mutex);
            _work_ready.wait(lock, stopToken,
                             [&] { return _pending_job.has_value() || _pending_owner_probe.has_value(); });
            if (stopToken.stop_requested())
                return;
            if (_pending_job) {
                jobOpt = std::move(_pending_job);
                _pending_job.reset();
            } else {
                probeOpt = std::move(_pending_owner_probe);
                _pending_owner_probe.reset();
            }
        }
        if (probeOpt) {
            OwnerProbe result{std::nullopt, probeOpt->revision, probeOpt->configuration};
            try {
                auto selectedPath = probeOpt->path;
                bool pointerOk = true;
                if (const auto resolved = resolveConfiguredFlowDevice(probeOpt->settings)) {
                    if (!looksLikePointerDevice(*resolved))
                        pointerOk = false;
                    else
                        selectedPath = resolved->path;
                }
                if (pointerOk && !selectedPath.empty()) {
                    std::lock_guard<std::mutex> ioLock(*_hid_io_mutex);
                    result.host = inferFlowChannelFromHidDevice(selectedPath, 150, nullptr, nullptr,
                                                                _owner_discovery_cache.get());
                }
            } catch (...) {
                // Missing/asleep/disconnected mouse is unknown, never peer ownership.
            }
            std::lock_guard lock(_work_mutex);
            _completed_owner_probe = result;
            continue;
        }
        SwitchJob job = std::move(*jobOpt);
        try {
            auto record = [&](std::string message) {
                std::lock_guard lock(_work_mutex);
                if (_completed_logs.size() < 32)
                    _completed_logs.push_back(std::move(message));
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
                else
                    for (const auto& device : enumerateHidrawDevices())
                        if (device.isLogitech && looksLikePointerDevice(device))
                            targets.push_back({device.path, job.mouseTarget, "mouse", &mouseCache});
            }
            for (const auto& [path, target, role, cache] : targets) {
                std::lock_guard ioLock(*_hid_io_mutex);
                if (job.generation != _switch_generation.load())
                    break;
                std::ostringstream diagnostics;
                const auto started = Clock::now();
                const auto result = switchDiscoveredHidToHostIndex(
                    target, job.policy.index, job.policy.timeoutMs.value_or(_per_device_timeout_ms), false,
                    &diagnostics, path, cache);
                std::ostringstream log;
                log << job.prefix << " async HID ChangeHost device=" << role << " path=" << path
                    << " -> hidHostValue=" << target << ' ' << (result.ok ? "ok " : "error ") << result.message
                    << " durationMs=" << elapsedMs(started);
                if (!diagnostics.str().empty())
                    log << '\n' << diagnostics.str();
                record(log.str());
            }
        } catch (...) {
            std::lock_guard lock(_work_mutex);
            if (_completed_logs.size() < 32)
                _completed_logs.push_back("async HID switch preparation failed");
        }
    }
}

void HIDHostSwitcher::joinPendingThreads() {
    {
        std::lock_guard lock(_work_mutex);
        ++_switch_generation;
        _pending_job.reset();
        _pending_owner_probe.reset();
        _completed_owner_probe.reset();
        _owner_probe_in_flight = false;
        _current_generation_origin.reset();
    }
    _worker.request_stop();
    if (_worker.joinable())
        _worker.join();
    drainLogs();
}

HIDHostSwitcher::~HIDHostSwitcher() {
    joinPendingThreads();
}

}  // namespace logi::flow::cli
