
#pragma once

#include "logi/flow/cli/CliTypes.hpp"
#include "logi/flow/cli/PeerState.hpp"

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <ostream>
#include <string>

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
    HIDHostSwitcher(const logi::flow::cli::PersistedPeerState& peerState, std::ostream& out, int perDeviceTimeoutMs,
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

private:
    struct AsyncLogState {
        explicit AsyncLogState(std::ostream& out) : out(out) {}

        std::ostream& out;
        std::mutex mutex;
    };

    const logi::flow::cli::PersistedPeerState& peerState;
    std::ostream& out;
    int perDeviceTimeoutMs;
    int dedupeMs;

    std::optional<std::uint32_t> lastHidSwitchTarget;
    logi::flow::cli::Clock::time_point lastHidSwitchAt;
    std::shared_ptr<AsyncLogState> asyncLog;
};

}  // namespace logi::flow::cli
