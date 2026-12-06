#pragma once

#include "logi/flow/lib/session/FlowSession.hpp"

#include <string_view>
#include <utility>

namespace logi::flow::session {

inline constexpr auto kFreshPairingWait = std::chrono::seconds(60);
inline constexpr auto kSavedPeerRetry = std::chrono::seconds(5);

enum class DisconnectedPeerAction {
    Wait,
    DiscardCandidate,
    Dial
};

struct DisconnectedPeerState {
    Clock::time_point nextConnect{};
    bool candidate{false};
    bool continuation{false};
    bool discarded{false};
    bool suppressed{false};
    bool savedReconnectEnabled{false};
};

[[nodiscard]] inline DisconnectedPeerAction nextDisconnectedPeerAction(const DisconnectedPeerState& peer,
                                                                       bool pairingAuthorized,
                                                                       Clock::time_point pairingUntil,
                                                                       bool removalGuard, Clock::time_point now) {
    if (peer.candidate && (!pairingAuthorized || (now >= pairingUntil && !peer.continuation)))
        return DisconnectedPeerAction::DiscardCandidate;
    if (!peer.discarded && !peer.suppressed && now >= peer.nextConnect &&
        (peer.candidate || (peer.savedReconnectEnabled && !removalGuard)))
        return DisconnectedPeerAction::Dial;
    return DisconnectedPeerAction::Wait;
}

struct GroupPairingAdmission {
    std::string endpoint;
    Clock::time_point deadline{};

    void observeSearch(std::string_view address, Clock::time_point now) {
        endpoint = address;
        deadline = now + std::chrono::seconds(30);
    }

    [[nodiscard]] std::optional<Clock::time_point> consume(std::string_view address, Clock::time_point now) {
        if (endpoint != address || now >= deadline)
            return std::nullopt;
        return std::exchange(deadline, {});
    }
};

[[nodiscard]] inline bool canContinueFreshPairing(SessionMode mode, const PeerState& peer, bool alreadyContinued,
                                                  Clock::duration elapsed) {
    return mode == SessionMode::FreshPairing && !alreadyContinued && peer.valid && !peer.confirmed &&
           peer.settingsCounter == 0 && !peer.peerHostName.empty() && elapsed >= kFreshPairingWait;
}

}
