
#pragma once

#include "logi/flow/cli/CliTypes.hpp"
#include "logi/flow/cli/DaemonSettings.hpp"
#include "logi/flow/cli/PeerState.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <ostream>
#include <string>
#include <thread>
#include <vector>

namespace logi::flow::cli {

// Bridges inbound "SetCurrentHost" frames from the peer to the
// local HID++ ChangeHost call.  Owns the dedup state
// (lastHidSwitchTarget / lastHidSwitchAt) and the mutex used
// to serialize concurrent log writes from the per-device
// worker threads the async path spawns.
struct HIDHostSwitcher {
    // `peerState` is read for host-slot resolution but never
    // mutated.  The out stream is shared with the rest of
    // commandServePeer (all writes go through it).
    //
    // At construction time the switcher resolves the configured
    // flow + keyboard devices by their `uniq` string (which is
    // stable across reboots) and caches the current /dev/hidrawN
    // paths.  This means the async HID ChangeHost worker threads
    // can fire immediately without re-enumerating /dev/hidraw*
    // on every switch.
    HIDHostSwitcher(const logi::flow::cli::PersistedPeerState& peerState,
                    const logi::flow::cli::DaemonSettings& daemonSettings, std::ostream& out, int perDeviceTimeoutMs,
                    int dedupeMs);

    // Map a remote Flow channel to the local HID host index.
    // Pure function: doesn't touch dedup state.
    [[nodiscard]] std::uint32_t hidHostIndexForSetCurrentHost(std::uint32_t remoteFlowChannel,
                                                              bool switchToPeerSlot) const;

    // Process a SetCurrentHost packet: log it, dedup against
    // the last switch target within dedupeMs, and if not a
    // duplicate, dispatch a per-device async HID ChangeHost
    // on a worker thread.  Reads `logi::flow::cli::Clock::now()` internally
    // for the dedup timestamp.
    void switchLocalHidFromSetCurrentHost(const std::string& innerPayload, const char* prefix, bool switchToPeerSlot);

    // Optimistic counterpart used when we already know the target
    // Flow channel locally and do not need to wait for the peer's
    // SetCurrentHost acknowledgement before queueing the HID switch.
    void switchLocalHidToFlowChannel(std::uint32_t remoteFlowChannel, const char* prefix, bool switchToPeerSlot);

    // Clear the duplicate-suppression window after the peer confirms
    // a locally initiated switch so future switches are not suppressed
    // by the earlier optimistic ChangeHost dispatch.
    void resetDedupState();

    // Join all pending async HID worker threads.  Called from the
    // destructor to prevent use-after-free of the captured ostream&
    // after the daemon session ends.
    void joinPendingThreads();

    ~HIDHostSwitcher();

private:
    struct AsyncLogState {
        explicit AsyncLogState(std::ostream& out) : out(out) {}

        std::ostream& out;
        std::mutex mutex;
    };

    const logi::flow::cli::PersistedPeerState& peerState;
    const logi::flow::cli::DaemonSettings& daemonSettings;
    std::ostream& out;
    int perDeviceTimeoutMs;
    int dedupeMs;

    // Cached /dev/hidrawN paths resolved from daemonSettings at
    // construction time by matching the `uniq` string.  Empty if
    // no configured device matched a currently-attached HID device.
    std::string cachedFlowDevicePath;
    std::string cachedKeyboardDevicePath;

    std::optional<std::uint32_t> lastHidSwitchTarget;
    logi::flow::cli::Clock::time_point lastHidSwitchAt;
    std::shared_ptr<AsyncLogState> asyncLog;

    // Track spawned async threads so they can be joined before the
    // switcher is destroyed, preventing use-after-free of the
    // captured ostream& reference in AsyncLogState.
    std::mutex threadsMutex;
    std::vector<std::thread> pendingThreads;
    std::atomic<bool> shuttingDown{false};

    [[nodiscard]] std::vector<std::string> preferredDevicePaths() const;
    void resolveDevicePaths();
    void queueAsyncHidSwitch(std::uint32_t remoteFlowChannel, const char* prefix, bool switchToPeerSlot);
};

}  // namespace logi::flow::cli
