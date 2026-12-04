#pragma once

#include "logi/flow/cli/AdvertisingState.hpp"
#include "logi/flow/cli/OutboundSessionState.hpp"
#include "logi/flow/cli/PeerConnectionState.hpp"
#include "logi/flow/cli/PeerState.hpp"
#include "logi/flow/cli/SessionRuntimeConfig.hpp"
#include "logi/flow/session/FlowSession.hpp"

#include <functional>
#include <iosfwd>
#include <string>

namespace logi::flow::cli {

// Host-side recovery bound, not a new wire heartbeat or protocol message.
inline constexpr std::int64_t kFreshPairingSettingsWaitMs = 60000;
[[nodiscard]] bool freshPairingSettingsWaitExpired(session::SessionMode mode, const session::SessionSnapshot& state,
                                                   std::int64_t elapsedMs);

// Daemon policy after an outbound attempt that began in a pairing window.
// Borrows daemon state; does not own a connection, send frames or perform HID I/O.
// The caller records the attempt/debounce timestamp and clears the consumed
// saved-peer queued flag before invoking this policy, as for non-pairing attempts.
struct PairingCompletionPolicy {
    const SessionRuntimeConfig& config;
    AdvertisingState& advertising;
    PeerConnectionState& connection;
    PersistedPeerState& peer;
    std::ostream& out;
    std::ostream& err;
    std::function<bool(const std::string&, const PersistedPeerState&)> removeState;

    // Preserve the observed priority: owner/heartbeat, then finalized Settings,
    // then a bounded provisional continuation, otherwise discard partial state.
    // A continuation does not confirm pairing or physical switching.
    // Call only for attempts that began as pairing, even if the window expired
    // while the connection ran. Saved reconnects do not use this completion path.
    void finishOutboundAttempt(const OutboundSessionState& attempt);
};

}  // namespace logi::flow::cli
