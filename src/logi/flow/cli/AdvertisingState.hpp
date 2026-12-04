
#pragma once

#include "logi/flow/cli/CliTypes.hpp"

#include <cstdint>
#include <iostream>
#include <limits>
#include <set>
#include <string>

namespace logi::flow::cli {

inline constexpr std::int64_t kPairAfterRemoveTimeoutMs = 30000;

// Per-session advertising window state.  Used by commandServePeer to
// track the "we are currently advertising our presence" decision
// together with the related pairing-mode sub-states (force-pair,
// after-remove handshake, etc.).
//
// Pure state container + a few predicate methods.  The methods take
// `daemonStart` and `out` as parameters rather than capturing them
// so the struct can be value-initialized at the top of the
// session function and queried anywhere later in the body.
struct AdvertisingState {
    // Sentinel value for untilMs meaning "advertise forever".
    static constexpr std::int64_t kForever = std::numeric_limits<std::int64_t>::max();

    // True when we're currently broadcasting discovery / beacon / ping
    // on the network.  set to kForever (== infinite) by default; to 0
    // by explicit "advertise stop" via the control plane.
    std::int64_t untilMs = 0;

    // --- pairing sub-window ---
    // True while a control "advertise pair" is active.
    bool pairAdvertise = false;
    // True after we already tried one outbound connection for the
    // current pairAdvertise cycle (prevents re-queue storms).
    bool pairOutboundAttempted = false;
    // True while a post-remove-from-flow pairing is in progress; the
    // peer is expected to come up via InitiateDiscovery rather than
    // Beacon/Ping.
    bool pairAdvertiseAfterRemove = false;
    // Grace window after a remove-from-flow event during which the
    // daemon only answers InitiateDiscovery from the peer.
    std::int64_t pairAfterRemoveDiscoveryOnlyUntilMs = 0;
    // Same idea, for the explicit-pairing "wait for InitiateDiscovery
    // before falling back to beacon" preference.
    std::int64_t pairAdvertiseDiscoveryOnlyUntilMs = 0;
    // Suppresses the "pairing after remove is waiting…" log spam to
    // one line per cycle.
    bool loggedPairAfterRemoveWait = false;

    // Track which peer addresses we've already answered with a
    // discovery reply this session, so we don't loop on a misbehaving
    // peer.
    std::set<std::string> pingedBeaconSources;

    // Build the initial state.  When manualAdvertise is true the
    // window starts closed; otherwise it opens to "forever".  If
    // removeGuardFile exists (e.g. from a previous crashed session
    // that saw remove-from-flow) we honor it by opening the
    // post-remove grace window to kForever too.
    static AdvertisingState makeInitial(bool manualAdvertise, const std::string& removeGuardFile);

    // A removed peer must not be allowed to recreate saved state through an
    // inbound TCP handshake until an explicit pairing action clears the guard.
    [[nodiscard]] bool removePendingGuardActive(logi::flow::cli::Clock::time_point daemonStart,
                                                const std::string& removeGuardFile) const;

    // True when the window is still open (== forever OR daemonStart + duration not yet hit).
    [[nodiscard]] bool advertisingActive(logi::flow::cli::Clock::time_point daemonStart) const;
    // True when the window is open *and* we're in a pairing cycle.
    [[nodiscard]] bool pairingAdvertiseActive(logi::flow::cli::Clock::time_point daemonStart) const;
    // Milliseconds left in the window, or -1 if forever.
    [[nodiscard]] std::int64_t advertiseRemainingMs(logi::flow::cli::Clock::time_point daemonStart) const;

    // Start the post-remove-from-flow guard (in-memory + removeGuardFile
    // on disk).  Returns false when the persistent guard could not be
    // written; the in-memory guard is still started for this session.
    bool startRemovePendingGuard(std::int64_t untilMs, const std::string& removeGuardFile, std::ostream& err);

    // Clear the post-remove-from-flow guard (in-memory + removeGuardFile
    // on disk).  Returns true if a guard was actually cleared.  Used
    // by explicit control-plane actions and by the pairing queue once
    // the expected discovery/ping source arrives.
    bool clearRemovePendingGuard(const char* reason, logi::flow::cli::Clock::time_point daemonStart,
                                 const std::string& removeGuardFile, std::ostream& out);
};

}  // namespace logi::flow::cli
