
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
#include <future>
#include <mutex>
#include <optional>
#include <ostream>
#include <string>
#include <thread>
#include <vector>

namespace logi::flow::cli {

// Bridges inbound "SetCurrentHost" frames from the peer to the
// local HID++ ChangeHost call. One worker and one replaceable pending job bound
// resource use; generations cancel superseded work between device operations.
struct HIDHostSwitcher {
    // `peerState` is read for host-slot resolution but never
    // mutated.  The out stream is shared with the rest of
    // commandServePeer (all writes go through it).
    //
    // Startup resolves current paths. Runtime reload replaces the cached
    // selections; stable-identity re-resolution happens off the tunnel loop.
    HIDHostSwitcher(const logi::flow::cli::PersistedPeerState& peerState,
                    const logi::flow::cli::DaemonSettings& daemonSettings, std::ostream& out, int perDeviceTimeoutMs,
                    int dedupeMs);

    // Map a remote Flow channel to the local HID host index.
    // Pure function: doesn't touch dedup state.
    [[nodiscard]] std::uint32_t hidHostIndexForSetCurrentHost(std::uint32_t remoteFlowChannel,
                                                              bool switchToPeerSlot) const;

    // Process a SetCurrentHost packet: log it, dedup against
    // the last switch target within dedupeMs, and if not a
    // duplicate, dispatch per-device HID ChangeHost on the bounded worker.
    // Reads `logi::flow::cli::Clock::now()` internally
    // for the dedup timestamp.
    void switchLocalHidFromSetCurrentHost(const std::string& innerPayload, const char* prefix, bool switchToPeerSlot,
                                        HidSwitchPolicy policy = {});

    // Optimistic counterpart used when we already know the target
    // Flow channel locally and do not need to wait for the peer's
    // SetCurrentHost acknowledgement before queueing the HID switch.
    void switchLocalHidToFlowChannel(std::uint32_t remoteFlowChannel, const char* prefix, bool switchToPeerSlot,
                                    HidSwitchPolicy policy = {});
    void refreshDeviceSettings();
    void setPeerKeyboardChannel(std::uint32_t channel);
    void cancelPendingSwitches();
    void setEnabled(bool enabled);

    // Clear the duplicate-suppression window after the peer confirms
    // a locally initiated switch so future switches are not suppressed
    // by the earlier optimistic ChangeHost dispatch.
    void resetDedupState();

    // Nonblocking on the Flow loop. Poll only the configured mouse's ChangeHost
    // currentHost on a worker, then publish native SetOwner after a positive
    // local observation. Never infer a peer owner from a timeout or switch ACK.
    bool serviceOwnership(FlowOwnership& ownership, bool canPublish, std::uint32_t localSlot,
                          int socket, const std::string& localHost, const Bytes& keyId, const Bytes& key,
                          bool* announced, std::ostream& err);
    int ownershipPollMs() const { return ownerProbe.valid() ? 50 : 1000; }

    // Cancel pending jobs, stop/join the worker and finish the bounded probe.
    // Idempotent; also called by the destructor.
    void joinPendingThreads();

    ~HIDHostSwitcher();

private:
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
    HidSwitchPolicy lastHidSwitchPolicy;
    logi::flow::cli::Clock::time_point lastHidSwitchAt;
    std::uint32_t peerKeyboardChannel = lib::unsetSettingsKeyboardChannel();
    bool enabled = true;
    bool allowFallback = true;
    bool hadConfiguredMouse = false;
    struct SwitchJob {
        std::uint64_t generation;
        std::uint32_t mouseTarget;
        std::uint32_t keyboardTarget;
        std::string prefix;
        DaemonSettings settings;
        std::string mousePath, keyboardPath;
        HidSwitchPolicy policy;
        bool allowFallback;
    };
    std::mutex workMutex;
    std::condition_variable workReady;
    std::optional<SwitchJob> pendingJob;
    std::vector<std::string> completedLogs;
    std::atomic<std::uint64_t> switchGeneration{0};
    bool stopping = false;
    std::thread worker;
    struct OwnerProbe {
        std::optional<int> host;
        std::uint64_t revision;
        std::uint64_t configuration;
    };
    std::shared_ptr<std::mutex> hidIoMutex = std::make_shared<std::mutex>();
    std::future<OwnerProbe> ownerProbe;
    Clock::time_point nextOwnerProbe{};

    void resolveDevicePaths();
    void queueAsyncHidSwitch(std::uint32_t remoteFlowChannel, const char* prefix, bool switchToPeerSlot,
                             HidSwitchPolicy policy);
    void runWorker();
    void drainLogs();
};

}  // namespace logi::flow::cli
