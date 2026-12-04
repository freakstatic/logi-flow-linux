#include "logi/flow/cli/PairingCompletionPolicy.hpp"

#include <ostream>

namespace logi::flow::cli {

bool freshPairingSettingsWaitExpired(session::SessionMode mode, const session::SessionSnapshot& state,
                                     std::int64_t elapsedMs) {
    return mode == session::SessionMode::FreshPairing && state.connected && state.active && state.peerChannelKnown &&
           !state.settingsReceived && !state.phaseComplete && !state.removed && !state.peer.confirmed &&
           elapsedMs >= kFreshPairingSettingsWaitMs;
}

void PairingCompletionPolicy::finishOutboundAttempt(const OutboundSessionState& attempt) {
    // Expiry leaves pairAdvertise set, whereas explicit stop clears it and
    // cancels queued work. A repeated Connect may instead queue saved recovery.
    const bool continuationRequested =
        advertising.pairAdvertise || (connection.queuedSavedPeerOutbound && !peer.peerAddress.empty() &&
                                      connection.pendingOutboundPeer == peer.peerAddress);
    advertising.pairAdvertise = false;
    advertising.pairAdvertiseAfterRemove = false;
    advertising.pairAdvertiseDiscoveryOnlyUntilMs = 0;
    advertising.untilMs = 0;
    connection.advertisePeerAddress.clear();
    connection.pendingOutboundPeer.clear();
    if (attempt.lastHandoffCompleted) {
        connection.reconnectEnabled = !config.noReconnect;
        connection.savedPeerPresenceEnabled = true;
        connection.savedPeerReconnectEnabled = !config.noReconnect;
        if (!config.noReconnect && peer.valid && !peer.peerAddress.empty()) {
            connection.pendingOutboundPeer = peer.peerAddress;
            connection.queuedSavedPeerOutbound = true;
            out << "pairing outbound reached owner/heartbeat; stopped advertising; queued immediate "
                   "saved-peer reconnect to "
                << peer.peerAddress << "\n";
        } else {
            out << "pairing outbound reached owner/heartbeat; stopped advertising; waiting for peer "
                   "inbound reconnect\n";
        }
    } else if (attempt.lastPaired) {
        connection.reconnectEnabled = !config.noReconnect;
        connection.savedPeerPresenceEnabled = true;
        connection.savedPeerReconnectEnabled = !config.noReconnect;
        if (!config.noReconnect && peer.valid && !peer.peerAddress.empty()) {
            connection.pendingOutboundPeer = peer.peerAddress;
            connection.queuedSavedPeerOutbound = true;
            out << "pairing outbound finalized Settings; kept paired state; queued immediate "
                   "saved-peer reconnect to "
                << peer.peerAddress << "\n";
        } else {
            out << "pairing outbound finalized Settings; kept paired state and stopped advertising; "
                   "waiting for peer inbound reconnect\n";
        }
    } else if (attempt.lastProvisionalContinuation && continuationRequested && !config.noReconnect && peer.valid &&
               !peer.confirmed && peer.settingsCounter == 0 && !peer.peerAddress.empty() &&
               !peer.peerHostName.empty()) {
        // Windows can retain the discovered row while withholding fresh Settings.
        // Reuse only the endpoint saved by this user-authorized attempt. The next
        // run is SavedReconnect and must confirm matching Settings normally; it
        // cannot request another fresh continuation or become paired on heartbeat.
        connection.reconnectEnabled = true;
        connection.savedPeerPresenceEnabled = true;
        connection.savedPeerReconnectEnabled = true;
        connection.pendingOutboundPeer = peer.peerAddress;
        connection.queuedSavedPeerOutbound = true;
        out << "fresh pairing Settings wait expired; retained unconfirmed candidate; queued one saved-peer "
               "continuation to "
            << peer.peerAddress << "\n";
    } else {
        const PersistedPeerState failedPeerState = peer;
        PersistedPeerState resetState;
        resetState.localHostName = config.localHostName;
        resetState.localChannel = static_cast<std::uint32_t>(config.localChannel);
        peer = resetState;
        connection.reconnectEnabled = false;
        connection.savedPeerPresenceEnabled = false;
        connection.savedPeerReconnectEnabled = false;
        if (failedPeerState.valid && !removeState(config.stateFile, failedPeerState))
            err << "failed to remove partial peer state " << config.stateFile << "\n";
        if (failedPeerState.valid && !removeState(config.lastPeerFile, failedPeerState))
            err << "failed to remove partial last-peer state " << config.lastPeerFile << "\n";
        out << "pairing outbound did not finalize Settings/owner; cleared partial state and stopped "
               "advertising\n";
    }
    out.flush();
}

}  // namespace logi::flow::cli
