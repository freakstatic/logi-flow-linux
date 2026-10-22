#pragma once

#include "logi/flow/cli/PeerState.hpp"

#include <string>

namespace logi::flow::cli {

// Connection-scoped readiness, not persisted pairing or packet-send policy.
// Keep refresh at the existing protocol transition points: in particular a
// saved outbound Settings reply does not itself refresh control readiness.
class SessionReadiness {
public:
    enum class Mode { Inbound, OutboundSaved, OutboundPairing };

    explicit SessionReadiness(Mode mode) : mode_(mode) {}

    void reset() {
        settingsFinalized_ = false;
        ownerHandshake_ = false;
        ready_ = false;
        removed_ = false;
    }

    void reset(Mode mode) {
        mode_ = mode;
        reset();
    }

    void finalizeSettings(bool finalized = true) {
        if (!removed_)
            settingsFinalized_ = finalized;
    }
    bool settingsFinalized() const { return settingsFinalized_; }

    // Inbound: our owner frame was sent. Outbound: peer owner was received.
    void noteOwnerHandshake() {
        if (!removed_)
            ownerHandshake_ = true;
    }
    void noteHeartbeatEchoed() {
        // Inbound heartbeat echo is not an ownership confirmation.
        if (!removed_ && mode_ != Mode::Inbound)
            ownerHandshake_ = true;
    }
    bool ownerHandshakeObserved() const { return ownerHandshake_; }

    void awaitOwnerHandshake() { ownerHandshake_ = false; }

    void remove() {
        reset();
        removed_ = true;
    }

    void refresh(bool connected, const PersistedPeerState& peer, bool peerChannelKnown) {
        const bool settingsReady = mode_ == Mode::OutboundSaved || settingsFinalized_;
        const bool channelReady = mode_ != Mode::Inbound || peerChannelKnown;
        ready_ = connected && paired(peer) && ownerHandshake_ && settingsReady && channelReady && !removed_;
    }

    bool ready() const { return ready_; }
    static bool paired(const PersistedPeerState& peer) { return peer.valid && peer.confirmed; }

    // Preserve the outbound runner's historical return-to-main-loop result.
    // Fresh pairing can finish its owner handshake before confirmed persistence;
    // this result must not be confused with control ready=1.
    bool outboundHandoffCompleted(const PersistedPeerState& peer, bool unpairRequested) const {
        return mode_ != Mode::Inbound && ownerHandshake_ && peer.valid &&
               (mode_ != Mode::OutboundSaved || peer.confirmed) && !removed_ && !unpairRequested;
    }

    std::string describe(bool connected, const PersistedPeerState& peer) const {
        return std::string("ready=") + (connected && ready_ ? "1" : "0") +
               " paired=" + (paired(peer) ? "1" : "0");
    }

private:
    Mode mode_;
    bool settingsFinalized_ = false;
    bool ownerHandshake_ = false;
    bool ready_ = false;
    bool removed_ = false;
};

}  // namespace logi::flow::cli
