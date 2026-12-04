
#pragma once

#include "logi/flow/cli/CliTypes.hpp"
#include "logi/flow/cli/DaemonSettings.hpp"
#include "logi/flow/cli/FlowOwnership.hpp"
#include "logi/flow/cli/HidSwitchPolicy.hpp"
#include "logi/flow/cli/PeerState.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <ostream>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace logi::flow::cli {

// Value snapshot for one peer connection. The worker never consults the
// selected/legacy peer after a job has been queued.
struct HidPeerTarget {
    std::string peerId;
    std::uint64_t connection = 0;
    std::uint32_t localChannel = 0;
    std::uint32_t peerChannel = 0;
    std::uint32_t localKeyboardChannel = lib::unsetSettingsKeyboardChannel();
    std::uint32_t peerKeyboardChannel = lib::unsetSettingsKeyboardChannel();
};

// Bridges inbound "SetCurrentHost" frames from the peer to the
// local HID++ ChangeHost call. One worker and one replaceable pending job bound
// resource use; generations cancel superseded work between device operations.
struct HIDHostSwitcher {
    // Startup resolves current paths. Runtime reload replaces the cached
    // selections; stable-identity re-resolution happens off the tunnel loop.
    HIDHostSwitcher(const logi::flow::cli::PersistedPeerState& peerState,
                    const logi::flow::cli::DaemonSettings& daemonSettings, std::ostream& out, int perDeviceTimeoutMs,
                    int dedupeMs);

    [[nodiscard]] std::uint32_t hidHostIndexForSetCurrentHost(std::uint32_t remoteFlowChannel,
                                                              bool switchToPeerSlot) const;

    void switchLocalHidFromSetCurrentHost(const std::string& innerPayload, const char* prefix, bool switchToPeerSlot,
                                          HidSwitchPolicy policy = {});

    void switchLocalHidToFlowChannel(std::uint32_t remoteFlowChannel, const char* prefix, bool switchToPeerSlot,
                                     HidSwitchPolicy policy = {});
    void switchForPeer(const HidPeerTarget& target, std::uint32_t remoteFlowChannel, const char* prefix, bool toPeer,
                       HidSwitchPolicy policy = {});
    void cancelPeerSwitches(const std::string& peerId, std::uint64_t connection);
    void resetPeerDedupState(const std::string& peerId, std::uint64_t connection);
    void refreshDeviceSettings();
    void setPeerKeyboardChannel(std::uint32_t channel);
    void cancelPendingSwitches();
    void setEnabled(bool enabled);

    // An ACK ends the optimistic dispatch's duplicate-suppression window.
    void resetDedupState();

    // Nonblocking on the Flow loop. Poll only the configured mouse's ChangeHost
    // currentHost on the persistent worker, then let FlowSession publish native
    // SetOwner after a positive local observation.
    void pollOwnership(FlowOwnership& ownership, std::uint32_t localSlot, std::ostream& err);
    [[nodiscard]] int ownershipPollMs() const;
    [[nodiscard]] std::shared_ptr<std::mutex> ioMutex() const noexcept { return _hid_io_mutex; }

    // Cancel pending jobs, stop/join the worker and finish the bounded probe.
    // Idempotent; also called by the destructor.
    void joinPendingThreads();

    ~HIDHostSwitcher();

private:
    const logi::flow::cli::PersistedPeerState& _peer_state;
    const logi::flow::cli::DaemonSettings& _daemon_settings;
    std::ostream& _out;
    int _per_device_timeout_ms;
    int _dedupe_ms;

    std::string _cached_flow_device_path;
    std::string _cached_keyboard_device_path;

    std::optional<std::uint32_t> _last_hid_switch_target;
    HidSwitchPolicy _last_hid_switch_policy;
    logi::flow::cli::Clock::time_point _last_hid_switch_at;
    std::uint32_t _peer_keyboard_channel = lib::unsetSettingsKeyboardChannel();
    bool _enabled = true;
    bool _allow_fallback = true;
    bool _had_configured_mouse = false;
    struct SwitchOrigin {
        std::string peerId;
        std::uint64_t connection = 0;
        friend bool operator==(const SwitchOrigin&, const SwitchOrigin&) = default;
    };
    // Only the latest physical dispatch can be a duplicate. Keeping one entry
    // also bounds state independently of reconnect count.
    std::optional<SwitchOrigin> _last_hid_switch_origin;
    std::uint32_t _last_keyboard_switch_target = lib::unsetSettingsKeyboardChannel();
    struct SwitchJob {
        std::uint64_t generation = 0;
        std::optional<SwitchOrigin> origin;
        std::uint32_t mouseTarget = 0;
        std::uint32_t keyboardTarget = lib::unsetSettingsKeyboardChannel();
        std::string prefix;
        DaemonSettings settings;
        std::string mousePath;
        std::string keyboardPath;
        HidSwitchPolicy policy;
        bool allowFallback = false;
    };
    std::mutex _work_mutex;
    std::condition_variable_any _work_ready;
    std::optional<SwitchJob> _pending_job;
    std::optional<SwitchOrigin> _current_generation_origin;
    std::vector<std::string> _completed_logs;
    std::atomic<std::uint64_t> _switch_generation{0};
    struct OwnerProbeRequest {
        std::string path;
        DaemonSettings settings;
        std::uint64_t revision = 0;
        std::uint64_t configuration = 0;
    };
    struct OwnerProbe {
        std::optional<int> host;
        std::uint64_t revision = 0;
        std::uint64_t configuration = 0;
    };
    std::shared_ptr<std::mutex> _hid_io_mutex = std::make_shared<std::mutex>();
    std::shared_ptr<HidppDiscoveryCache> _owner_discovery_cache = std::make_shared<HidppDiscoveryCache>();
    std::optional<OwnerProbeRequest> _pending_owner_probe;
    std::optional<OwnerProbe> _completed_owner_probe;
    bool _owner_probe_in_flight = false;
    Clock::time_point _next_owner_probe{};
    // Declared last so the worker thread stops and joins before shared state tears down.
    std::jthread _worker;

    [[nodiscard]] bool workerStopped() const noexcept {
        return !_worker.joinable() || _worker.get_stop_token().stop_requested();
    }
    void resolveDevicePaths();
    void queueAsyncHidSwitch(std::uint32_t remoteFlowChannel, const char* prefix, bool switchToPeerSlot,
                             HidSwitchPolicy policy);
    void queueSwitch(std::optional<SwitchOrigin> origin, std::uint32_t remoteFlowChannel, std::uint32_t mouseTarget,
                     std::uint32_t keyboardTarget, const char* prefix, HidSwitchPolicy policy);
    void resetDedupStateLocked();
    void runWorker(const std::stop_token& stopToken);
    void drainLogs();
};

}  // namespace logi::flow::cli
