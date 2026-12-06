#pragma once

#include "logi/flow/lib/session/GroupHandoff.hpp"
#include "logi/flow/lib/session/GroupPairing.hpp"

namespace logi::flow::session {

class GroupCoordinator {
public:
    void openPairing(std::string address, Clock::time_point deadline) {
        _pairing_address = std::move(address);
        _pairing_until = deadline;
        _pairing_authorized = true;
    }

    void closePairing() { _pairing_authorized = false; }

    void stopPairing() {
        closePairing();
        _pairing_until = {};
        clearSearch();
    }

    [[nodiscard]] bool pairingAuthorized() const { return _pairing_authorized; }
    [[nodiscard]] bool pairingOpen(Clock::time_point now) const { return _pairing_authorized && now < _pairing_until; }
    [[nodiscard]] const std::string& pairingAddress() const { return _pairing_address; }
    [[nodiscard]] bool matchesPairingAddress(std::string_view address) const {
        return _pairing_address.empty() || _pairing_address == address;
    }

    void observeSearch(std::string_view address, Clock::time_point now) { _search.observeSearch(address, now); }
    void clearSearch() { _search = {}; }

    void admitSearchConnection(const std::string& address, Clock::time_point now) {
        if (!_pairing_authorized)
            if (const auto deadline = _search.consume(address, now))
                openPairing(address, *deadline);
    }

    [[nodiscard]] bool takePresenceDue(Clock::time_point now) {
        if (!pairingOpen(now) || now < _next_presence)
            return false;
        _next_presence = now + std::chrono::seconds(1);
        return true;
    }

    [[nodiscard]] DisconnectedPeerAction disconnectedAction(const DisconnectedPeerState& peer, bool removalGuard,
                                                            Clock::time_point now) const {
        return nextDisconnectedPeerAction(peer, _pairing_authorized, _pairing_until, removalGuard, now);
    }

    GroupHandoff handoff;

private:
    std::string _pairing_address;
    Clock::time_point _pairing_until{};
    bool _pairing_authorized{false};
    GroupPairingAdmission _search;
    Clock::time_point _next_presence{};
};

}
