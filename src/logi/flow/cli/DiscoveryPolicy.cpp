
#include "logi/flow/cli/DiscoveryPolicy.hpp"

#include "logi/flow/cli/CliCommon.hpp"

namespace logi::flow::cli {

bool DiscoveryPolicy::refreshPeerAddressFromDiscovery(const std::string& address,
                                                      const std::optional<std::uint32_t>& channel,
                                                      const std::string& hostName, const char* source) {
    if (!matcher.discoveryLooksLikeSavedPeer(address, channel, hostName))
        return false;

    bool changed = false;
    if (peerState.peerAddress != address || (!hostName.empty() && peerState.peerHostName != hostName)) {
        out << "peer discovery refreshed saved peer from " << peerState.peerHostName << "@" << peerState.peerAddress
            << " to " << (!hostName.empty() ? hostName : peerState.peerHostName) << "@" << address << " via " << source;
        if (channel)
            out << " flowChannel=" << *channel;
        out << "\n";
        peerState.peerAddress = address;
        if (!hostName.empty())
            peerState.peerHostName = hostName;
        if (!saveKnownPeerState(peerState))
            out << "warning: discovered peer address updated for this runtime but could not be persisted\n";
        changed = true;
    }
    return changed;
}

bool DiscoveryPolicy::explicitAdvertisePeerMatches(const std::string& address) const {
    return adState.advertisingActive(daemonStart) &&
           ((!peerAddress.empty() && address == peerAddress) ||
            (!connection.advertisePeerAddress.empty() && address == connection.advertisePeerAddress));
}

bool DiscoveryPolicy::shouldAnswerInitiateDiscovery(const std::string& address,
                                                    const std::optional<std::uint32_t>& channel,
                                                    const std::string& hostName) const {
    if (matcher.discoveryLooksLikeSavedPeer(address, channel, hostName) ||
        matcher.presenceLooksLikeSavedPeer(address, channel, hostName) || explicitAdvertisePeerMatches(address))
        return true;
    return adState.advertisingActive(daemonStart) && peerAddress.empty() &&
           (!peerState.valid || adState.pairingAdvertiseActive(daemonStart));
}

bool DiscoveryPolicy::shouldAnswerBeacon(const std::string& address, const std::optional<std::uint32_t>& channel,
                                         const std::string& hostName) const {
    static_cast<void>(channel);
    static_cast<void>(hostName);
    if (logi::flow::cli::elapsedMs(daemonStart) < adState.pairAfterRemoveDiscoveryOnlyUntilMs)
        return false;
    if (adState.pairingAdvertiseActive(daemonStart) && adState.pairAdvertiseAfterRemove && peerAddress.empty() &&
        !connection.postRemovePairingSessionActive)
        return false;
    if (logi::flow::cli::elapsedMs(daemonStart) < adState.pairAdvertiseDiscoveryOnlyUntilMs)
        return false;
    if (adState.pairingAdvertiseActive(daemonStart) && peerAddress.empty())
        return true;
    if (adState.advertisingActive(daemonStart) && peerAddress.empty() && !peerState.valid)
        return true;
    return explicitAdvertisePeerMatches(address);
}

}  // namespace logi::flow::cli
