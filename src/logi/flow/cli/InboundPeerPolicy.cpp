#include "logi/flow/cli/InboundPeerPolicy.hpp"

#include <algorithm>
#include <ostream>

namespace logi::flow::cli {

InboundAdmission InboundPeerPolicy::evaluate(const std::string& address) const {
    if (advertising.removePendingGuardActive(daemonStart, config.removeGuardFile) &&
        !advertising.pairingAdvertiseActive(daemonStart)) {
        out << "rejected inbound Flow connection from " << address
            << " during remove-from-flow guard; explicit pairing is required\n";
        return InboundAdmission::RejectedRemovalGuard;
    }
    bool knownPeer = peer.valid && peer.peerAddress == address;
    if (!knownPeer) {
        const auto saved = loadSavedPeers(config.stateFile);
        knownPeer =
            std::ranges::any_of(saved.peers, [&](const auto& savedPeer) { return savedPeer.peerAddress == address; });
    }
    const bool pairingWindow = advertising.pairingAdvertiseActive(daemonStart) ||
                               (!config.manualAdvertise && !peer.valid && advertising.advertisingActive(daemonStart));
    const bool requestedAddress =
        (peerAddress.empty() || peerAddress == address) &&
        (connection.advertisePeerAddress.empty() || connection.advertisePeerAddress == address);
    if (!knownPeer && !(pairingWindow && requestedAddress)) {
        out << "rejected unknown inbound Flow peer " << address << "; explicit pairing is required\n";
        return InboundAdmission::RejectedUnknownPeer;
    }
    return InboundAdmission::Accepted;
}

}  // namespace logi::flow::cli
