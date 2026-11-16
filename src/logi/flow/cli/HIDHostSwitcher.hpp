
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
    void switchForPeer(const HidPeerTarget& target, std::uint32_t remoteFlowChannel, const char* prefix,
                       bool toPeer, HidSwitchPolicy policy = {});
    void cancelPeerSwitches(const std::string& peerId, std::uint64_t connection);
    void resetPeerDedupState(const std::string& peerId, std::uint64_t connection);
    void refreshDeviceSettings();
    void setPeerKeyboardChannel(std::uint32_t channel);
    void cancelPendingSwitches();
    void setEnabled(bool enabled);

    // An ACK ends the optimistic dispatch's duplicate-suppression window.
    void resetDedupState();

    // Nonblocking on the Flow loop. Poll only the configured mouse's ChangeHost
    // currentHost on a worker, then publish native SetOwner after a positive
    // local observation. Never infer a peer owner from a timeout or switch ACK.
    // Legacy fd-based publication helper. Active runners use pollOwnership and
    // let FlowSession publish native owner actions through the explicit writer.
    bool serviceOwnership(FlowOwnership& ownership, bool canPublish, std::uint32_t localSlot,
                          int socket, const std::string& localHost, const Bytes& keyId, const Bytes& key,
                          bool* announced, std::ostream& err);
    void pollOwnership(FlowOwnership& ownership, std::uint32_t localSlot, std::ostream& err);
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

    std::string cachedFlowDevicePath;
    std::string cachedKeyboardDevicePath;

    std::optional<std::uint32_t> lastHidSwitchTarget;
    HidSwitchPolicy lastHidSwitchPolicy;
    logi::flow::cli::Clock::time_point lastHidSwitchAt;
    std::uint32_t peerKeyboardChannel = lib::unsetSettingsKeyboardChannel();
    bool enabled = true;
    bool allowFallback = true;
    bool hadConfiguredMouse = false;
    struct SwitchOrigin {
        std::string peerId;
        std::uint64_t connection = 0;
        friend bool operator==(const SwitchOrigin&, const SwitchOrigin&) = default;
    };
    // Only the latest physical dispatch can be a duplicate. Keeping one entry
    // also bounds state independently of reconnect count.
    std::optional<SwitchOrigin> lastHidSwitchOrigin;
    std::uint32_t lastKeyboardSwitchTarget = lib::unsetSettingsKeyboardChannel();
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
    std::mutex workMutex;
    std::condition_variable workReady;
    std::optional<SwitchJob> pendingJob;
    std::optional<SwitchOrigin> currentGenerationOrigin;
    std::vector<std::string> completedLogs;
    std::atomic<std::uint64_t> switchGeneration{0};
    bool stopping = false;
    std::thread worker;
    struct OwnerProbe {
        std::optional<int> host;
        std::uint64_t revision = 0;
        std::uint64_t configuration = 0;
    };
    std::shared_ptr<std::mutex> hidIoMutex = std::make_shared<std::mutex>();
    std::shared_ptr<HidppDiscoveryCache> ownerDiscoveryCache = std::make_shared<HidppDiscoveryCache>();
    std::future<OwnerProbe> ownerProbe;
    Clock::time_point nextOwnerProbe{};

    void resolveDevicePaths();
    void queueAsyncHidSwitch(std::uint32_t remoteFlowChannel, const char* prefix, bool switchToPeerSlot,
                             HidSwitchPolicy policy);
    void queueSwitch(std::optional<SwitchOrigin> origin, std::uint32_t remoteFlowChannel,
                     std::uint32_t mouseTarget, std::uint32_t keyboardTarget, const char* prefix,
                     HidSwitchPolicy policy);
    void resetDedupStateLocked();
    void runWorker();
    void drainLogs();
};

}  // namespace logi::flow::cli
