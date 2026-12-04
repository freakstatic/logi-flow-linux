#pragma once

#include "logi/flow/lib/session/PeerState.hpp"

#include <string>

namespace logi::flow::session {

// Connection-scoped readiness, not persisted pairing or packet-send policy.
// Keep refresh at the existing protocol transition points: in particular a
// saved outbound Settings reply does not itself refresh control readiness.
class SessionReadiness {
public:
    enum class Mode {
        Inbound,
        OutboundSaved,
        OutboundPairing
    };

    explicit SessionReadiness(Mode mode) : _mode(mode) {}

    void reset() {
        _settings_finalized = false;
        _owner_handshake = false;
        _confirmed_handoff_required = false;
        _ready = false;
        _removed = false;
    }

    void reset(Mode mode) {
        _mode = mode;
        reset();
    }

    void finalizeSettings(bool finalized = true) {
        if (!_removed)
            _settings_finalized = finalized;
    }
    bool settingsFinalized() const { return _settings_finalized; }

    // Inbound: our owner frame was sent. Outbound: peer owner was received.
    void noteOwnerHandshake() {
        if (!_removed)
            _owner_handshake = true;
    }
    void noteHeartbeatEchoed() {
        // Inbound heartbeat echo is not an ownership confirmation.
        if (!_removed && _mode != Mode::Inbound)
            _owner_handshake = true;
    }
    bool ownerHandshakeObserved() const { return _owner_handshake; }

    void awaitOwnerHandshake() { _owner_handshake = false; }
    void requireConfirmedHandoff() { _confirmed_handoff_required = true; }

    void remove() {
        reset();
        _removed = true;
    }

    void refresh(bool connected, const PeerState& peer, bool peerChannelKnown) {
        const bool settingsReady = _mode == Mode::OutboundSaved || _settings_finalized;
        const bool channelReady = _mode != Mode::Inbound || peerChannelKnown;
        _ready = connected && paired(peer) && _owner_handshake && settingsReady && channelReady && !_removed;
    }

    bool ready() const { return _ready; }
    static bool paired(const PeerState& peer) { return peer.valid && peer.confirmed; }

    // Preserve the outbound runner's historical return-to-main-loop result.
    // Fresh pairing can finish its owner handshake before confirmed persistence;
    // this result must not be confused with control ready=1. A vacant-local-row
    // reconciliation explicitly requires confirmed persistence even here.
    bool outboundHandoffCompleted(const PeerState& peer, bool unpairRequested) const {
        return _mode != Mode::Inbound && _owner_handshake && peer.valid &&
               (!_confirmed_handoff_required || peer.confirmed) && (_mode != Mode::OutboundSaved || peer.confirmed) &&
               !_removed && !unpairRequested;
    }

    std::string describe(bool connected, const PeerState& peer) const {
        return std::string("ready=") + (connected && _ready ? "1" : "0") + " paired=" + (paired(peer) ? "1" : "0");
    }

private:
    Mode _mode;
    bool _settings_finalized = false;
    bool _owner_handshake = false;
    bool _confirmed_handoff_required = false;
    bool _ready = false;
    bool _removed = false;
};

}  // namespace logi::flow::session
