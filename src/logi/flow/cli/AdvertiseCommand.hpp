#pragma once

#include "logi/flow/cli/AdvertisingState.hpp"
#include "logi/flow/cli/PeerConnectionState.hpp"
#include "logi/flow/cli/PeerState.hpp"

#include <functional>
#include <iosfwd>
#include <optional>

namespace logi::flow::cli {

enum class AdvertiseMode {
    Start,
    Stop
};

struct AdvertiseRequest {
    AdvertiseMode mode = AdvertiseMode::Start;
    int durationMs = 30000;
    std::string peerAddress{};
    bool forcePair = false;
    bool postRemove = false;
};

// Existing control grammar: stop bypasses validation; nonempty ms takes priority
// over seconds; invalid peer addresses take diagnostic priority over durations.
// Unknown tokens remain ignored. Errors are complete local control reply lines.
[[nodiscard]] std::optional<AdvertiseRequest> parseAdvertiseRequest(const Args& tokens, Bytes* error);

// Daemon-local advertise policy, not Flow session readiness or packet encoding.
// Borrows live state. File deletion and presence sending are host-side effects;
// tests inject them without networking or touching saved user peers.
struct AdvertiseCommandPolicy {
    PersistedPeerState& peerState;
    AdvertisingState& adState;
    PeerConnectionState& connection;
    const Clock::time_point& daemonStart;
    const int& localChannel;
    const std::string& removeGuardFile;
    const std::string& stateFile;
    const std::string& lastPeerFile;
    const std::string& peerAddress;
    const std::string& broadcastAddress;
    const bool& noReconnect;
    std::ostream& out;
    std::function<bool(const std::string&)> removeStateFile;
    std::function<void(const std::string&)> sendPresence;

    // Apply only successfully parsed requests. Stop is intentionally distinct
    // from unpair/removal: it must not delete peers or clear removal guards.
    [[nodiscard]] Bytes apply(const AdvertiseRequest& request);

private:
    void broadcastPresence() const;
};

}  // namespace logi::flow::cli
