#include "logi/flow/cli/PairingCompletionPolicy.hpp"

#include <iostream>
#include <sstream>
#include <stdexcept>
#include <tuple>
#include <utility>
#include <vector>

namespace {
namespace cli = logi::flow::cli;

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

bool samePeer(const cli::PersistedPeerState& a, const cli::PersistedPeerState& b) {
    return std::tie(a.valid, a.confirmed, a.peerAddress, a.peerHostName, a.localHostName, a.localChannel, a.peerChannel,
                    a.settingsCounter, a.enabled) == std::tie(b.valid, b.confirmed, b.peerAddress, b.peerHostName,
                                                              b.localHostName, b.localChannel, b.peerChannel,
                                                              b.settingsCounter, b.enabled);
}

struct Fixture {
    cli::SessionRuntimeConfig config;
    cli::AdvertisingState advertising;
    cli::PeerConnectionState connection;
    cli::PersistedPeerState peer;
    std::ostringstream out, err;
    std::vector<std::pair<std::string, cli::PersistedPeerState>> removals;
    bool removePrimary = true;
    bool removeMirror = true;
    cli::PairingCompletionPolicy policy;

    Fixture()
        : policy{
              .config = config,
              .advertising = advertising,
              .connection = connection,
              .peer = peer,
              .out = out,
              .err = err,
              .removeState =
                  [&](const std::string& path, const cli::PersistedPeerState& failed) {
                      require(!peer.valid && peer.localHostName == config.localHostName &&
                                  peer.localChannel == static_cast<std::uint32_t>(config.localChannel) &&
                                  !connection.reconnectEnabled && !connection.savedPeerPresenceEnabled &&
                                  !connection.savedPeerReconnectEnabled && advertising.untilMs == 0 &&
                                  connection.pendingOutboundPeer.empty(),
                              "partial peer removal ran before runtime state was reset");
                      removals.emplace_back(path, failed);
                      return path == config.stateFile ? removePrimary : removeMirror;
                  },
          } {
        config.localHostName = "linux-fixture";
        config.localChannel = 0;
        config.stateFile = "/synthetic/peers";
        config.lastPeerFile = "/synthetic/peers.last";
        advertising.untilMs = cli::AdvertisingState::kForever;
        advertising.pairAdvertise = true;
        advertising.pairAdvertiseAfterRemove = true;
        advertising.pairAdvertiseDiscoveryOnlyUntilMs = 12345;
        advertising.pairOutboundAttempted = true;
        advertising.pairAfterRemoveDiscoveryOnlyUntilMs = 23456;
        advertising.loggedPairAfterRemoveWait = true;
        advertising.pingedBeaconSources = {"192.0.2.10"};
        connection.advertisePeerAddress = "192.0.2.11";
        connection.pendingOutboundPeer = "192.0.2.12";
        connection.postRemovePairingSessionActive = true;
        connection.lastSavedPeerOutboundMs = 34567;
        // The main loop clears this before invoking completion, including when
        // the attempt failed. Completion only sets it again if it queues work.
        connection.queuedSavedPeerOutbound = false;
        peer.valid = true;
        peer.confirmed = false;
        peer.peerAddress = "192.0.2.13";
        peer.peerHostName = "windows-fixture";
        peer.localHostName = "old-linux-name";
        peer.localChannel = 2;
        peer.peerChannel = 1;
        peer.settingsCounter = 17;
        peer.enabled = false;
    }

    void setGates(int bits) {
        connection.reconnectEnabled = bits & 1;
        connection.savedPeerPresenceEnabled = bits & 2;
        connection.savedPeerReconnectEnabled = bits & 4;
    }

    void checkClosedWindowAndUnrelatedState() const {
        require(!advertising.pairAdvertise && !advertising.pairAdvertiseAfterRemove &&
                    advertising.pairAdvertiseDiscoveryOnlyUntilMs == 0 && advertising.untilMs == 0 &&
                    connection.advertisePeerAddress.empty(),
                "pairing completion did not close the advertising window");
        require(advertising.pairOutboundAttempted && advertising.pairAfterRemoveDiscoveryOnlyUntilMs == 23456 &&
                    advertising.loggedPairAfterRemoveWait &&
                    advertising.pingedBeaconSources == std::set<std::string>{"192.0.2.10"} &&
                    connection.postRemovePairingSessionActive && connection.lastSavedPeerOutboundMs == 34567,
                "completion changed an unrelated guard, discovery set or debounce timestamp");
    }
};

void successfulAttemptMatrix() {
    // Both result flags true must choose the owner/heartbeat branch. A result
    // flag is authoritative here: confirmation/enable policy belongs upstream.
    for (int flags = 1; flags < 4; ++flags) {
        for (int options = 0; options < 32; ++options) {
            for (int gates = 0; gates < 8; ++gates) {
                Fixture fixture;
                fixture.setGates(gates);
                fixture.config.noReconnect = options & 1;
                fixture.peer.valid = options & 2;
                if (options & 4)
                    fixture.peer.peerAddress.clear();
                fixture.peer.confirmed = options & 8;
                fixture.peer.enabled = options & 16;
                const auto before = fixture.peer;
                const cli::OutboundSessionState attempt{.active = false,
                                                        .lastHandoffCompleted = static_cast<bool>(flags & 1),
                                                        .lastPaired = static_cast<bool>(flags & 2)};
                fixture.policy.finishOutboundAttempt(attempt);
                const bool queue = !fixture.config.noReconnect && before.valid && !before.peerAddress.empty();
                require(fixture.connection.reconnectEnabled == !fixture.config.noReconnect &&
                            fixture.connection.savedPeerPresenceEnabled &&
                            fixture.connection.savedPeerReconnectEnabled == !fixture.config.noReconnect,
                        "successful completion conflated presence and reconnect policy");
                require(fixture.connection.pendingOutboundPeer == (queue ? before.peerAddress : "") &&
                            fixture.connection.queuedSavedPeerOutbound == queue,
                        "successful completion queued the wrong reconnect or retained stale work");
                require(samePeer(fixture.peer, before) && fixture.removals.empty() && fixture.err.str().empty(),
                        "successful completion changed or removed persisted peer metadata");
                const std::string expected =
                    flags & 1 ? (queue ? "pairing outbound reached owner/heartbeat; stopped advertising; queued "
                                         "immediate saved-peer reconnect to 192.0.2.13\n"
                                       : "pairing outbound reached owner/heartbeat; stopped advertising; waiting for "
                                         "peer inbound reconnect\n")
                              : (queue ? "pairing outbound finalized Settings; kept paired state; queued immediate "
                                         "saved-peer reconnect to 192.0.2.13\n"
                                       : "pairing outbound finalized Settings; kept paired state and stopped "
                                         "advertising; waiting for peer inbound reconnect\n");
                require(fixture.out.str() == expected,
                        "success diagnostics or owner/Settings outcome priority changed");
                fixture.checkClosedWindowAndUnrelatedState();
            }
        }
    }
}

void failedAttemptMatrix() {
    for (int options = 0; options < 16; ++options) {
        for (int gates = 0; gates < 8; ++gates) {
            Fixture fixture;
            fixture.setGates(gates);
            fixture.peer.valid = options & 1;
            fixture.config.noReconnect = options & 2;
            fixture.removePrimary = options & 4;
            fixture.removeMirror = options & 8;
            const auto before = fixture.peer;
            fixture.policy.finishOutboundAttempt({});
            cli::PersistedPeerState reset;
            reset.localHostName = fixture.config.localHostName;
            reset.localChannel = static_cast<std::uint32_t>(fixture.config.localChannel);
            require(samePeer(fixture.peer, reset) && !fixture.connection.reconnectEnabled &&
                        !fixture.connection.savedPeerPresenceEnabled && !fixture.connection.savedPeerReconnectEnabled &&
                        fixture.connection.pendingOutboundPeer.empty() && !fixture.connection.queuedSavedPeerOutbound,
                    "failed completion retained partial metadata or reconnect work");
            require(fixture.removals.size() == (before.valid ? 2u : 0u),
                    "invalid peer cleanup or removal count changed");
            if (before.valid) {
                require(fixture.removals[0].first == fixture.config.stateFile &&
                            fixture.removals[1].first == fixture.config.lastPeerFile &&
                            samePeer(fixture.removals[0].second, before) &&
                            samePeer(fixture.removals[1].second, before),
                        "cleanup lost the original peer snapshot, removal order or mirror attempt");
            }
            std::string errors;
            if (before.valid && !fixture.removePrimary)
                errors += "failed to remove partial peer state /synthetic/peers\n";
            if (before.valid && !fixture.removeMirror)
                errors += "failed to remove partial last-peer state /synthetic/peers.last\n";
            require(fixture.err.str() == errors && fixture.out.str() ==
                                                       "pairing outbound did not finalize Settings/owner; cleared "
                                                       "partial state and stopped advertising\n",
                    "failed completion diagnostics changed or removal failure stopped cleanup");
            fixture.checkClosedWindowAndUnrelatedState();
        }
    }
}

void completionUsesCurrentStateAfterWindowExpiry() {
    Fixture fixture;
    // The caller remembered this was a pairing attempt before connecting. The
    // window can expire and the peer can change while the runner services it.
    fixture.advertising.untilMs = 1;
    fixture.peer.peerAddress = "192.0.2.99";
    fixture.config.localChannel = 3;
    fixture.policy.finishOutboundAttempt({.active = false, .lastHandoffCompleted = false, .lastPaired = true});
    require(fixture.connection.pendingOutboundPeer == "192.0.2.99",
            "completion ignored the live peer or expired window");
    fixture.connection.queuedSavedPeerOutbound = false;
    fixture.policy.finishOutboundAttempt({});
    require(fixture.peer.localChannel == 3, "failed completion did not preserve the configured local channel");
}

void freshSettingsWaitBound() {
    namespace session = logi::flow::session;
    session::SessionSnapshot waiting;
    waiting.connected = waiting.active = waiting.peerChannelKnown = true;
    waiting.peer.valid = true;
    waiting.peer.confirmed = false;
    waiting.frames = 5;  // Heartbeats do not imply Settings confirmation.
    require(!cli::freshPairingSettingsWaitExpired(session::SessionMode::FreshPairing, waiting, 59999) &&
                cli::freshPairingSettingsWaitExpired(session::SessionMode::FreshPairing, waiting, 60000),
            "fresh Settings startup bound ignored elapsed time or treated heartbeats as pairing");
    for (auto mode :
         {session::SessionMode::SavedReconnect, session::SessionMode::PostRemovePairing, session::SessionMode::Inbound})
        require(!cli::freshPairingSettingsWaitExpired(mode, waiting, 120000),
                "fresh continuation leaked into another handshake mode");
    for (int condition = 0; condition < 7; ++condition) {
        auto state = waiting;
        switch (condition) {
            case 0:
                state.connected = false;
                break;
            case 1:
                state.active = false;
                break;
            case 2:
                state.peerChannelKnown = false;
                break;
            case 3:
                state.settingsReceived = true;
                break;
            case 4:
                state.phaseComplete = true;
                break;
            case 5:
                state.removed = true;
                break;
            case 6:
                state.peer.confirmed = true;
                break;
        }
        require(!cli::freshPairingSettingsWaitExpired(session::SessionMode::FreshPairing, state, 120000),
                "startup recovery ignored Settings/removal/connection eligibility");
    }
}

void provisionalContinuation() {
    for (int invalid = 0; invalid < 8; ++invalid) {
        Fixture f;
        f.peer.settingsCounter = 0;
        if (invalid == 1)
            f.config.noReconnect = true;
        if (invalid == 2)
            f.peer.valid = false;
        if (invalid == 3)
            f.peer.confirmed = true;
        if (invalid == 4)
            f.peer.settingsCounter = 1;
        if (invalid == 5)
            f.peer.peerAddress.clear();
        if (invalid == 6)
            f.peer.peerHostName.clear();
        if (invalid == 7)
            f.advertising.pairAdvertise = false;  // Explicit stop, unlike natural expiry.
        const auto before = f.peer;
        f.policy.finishOutboundAttempt({.lastProvisionalContinuation = true});
        if (invalid == 0) {
            require(samePeer(f.peer, before) && !f.peer.confirmed && f.removals.empty() &&
                        f.connection.reconnectEnabled && f.connection.savedPeerPresenceEnabled &&
                        f.connection.savedPeerReconnectEnabled && f.connection.queuedSavedPeerOutbound &&
                        f.connection.pendingOutboundPeer == before.peerAddress &&
                        f.out.str().find("retained unconfirmed candidate; queued one saved-peer continuation") !=
                            std::string::npos,
                    "continuation discarded the candidate, confirmed it, or failed to queue recovery");
        } else {
            require(!f.peer.valid && f.connection.pendingOutboundPeer.empty() &&
                        !f.connection.savedPeerReconnectEnabled && !f.connection.queuedSavedPeerOutbound,
                    "ineligible continuation retained partial state or overrode no-reconnect");
        }
        f.checkClosedWindowAndUnrelatedState();
    }
    Fixture repeatedConnect;
    repeatedConnect.peer.settingsCounter = 0;
    repeatedConnect.advertising.pairAdvertise = false;
    repeatedConnect.connection.pendingOutboundPeer = repeatedConnect.peer.peerAddress;
    repeatedConnect.connection.queuedSavedPeerOutbound = true;
    repeatedConnect.policy.finishOutboundAttempt({.lastProvisionalContinuation = true});
    require(repeatedConnect.peer.valid && !repeatedConnect.peer.confirmed && repeatedConnect.removals.empty() &&
                repeatedConnect.connection.pendingOutboundPeer == repeatedConnect.peer.peerAddress &&
                repeatedConnect.connection.queuedSavedPeerOutbound,
            "repeated Connect lost its requested provisional recovery when the original attempt expired");
}
}  // namespace

int main() {
    try {
        successfulAttemptMatrix();
        failedAttemptMatrix();
        completionUsesCurrentStateAfterWindowExpiry();
        freshSettingsWaitBound();
        provisionalContinuation();
    } catch (const std::exception& error) {
        std::cerr << "Pairing completion policy test failed: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
