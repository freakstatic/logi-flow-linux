
#include "logi/flow/cli/PeerMatcher.hpp"

namespace logi::flow::cli {

bool PeerMatcher::discoveryChannelMatchesSavedPeer(std::uint32_t discoveredChannel) const {
    if (!this->peerState.valid)
        return false;

    const std::uint32_t savedZeroBased = this->peerState.peerChannel;
    if (discoveredChannel == savedZeroBased)
        return true;

    const std::uint32_t savedOneBased = savedZeroBased + 1;
    return discoveredChannel == savedOneBased;
}

bool PeerMatcher::savedPeerMatchesDiscovery(const std::string& address, const std::optional<std::uint32_t>& channel,
                                            const std::string& hostName) const {
    if (!this->peerState.valid || address.empty())
        return false;
    if (address == this->peerState.peerAddress)
        return true;
    if (hostName.empty() || this->peerState.peerHostName.empty() || hostName != this->peerState.peerHostName)
        return false;
    return !channel || discoveryChannelMatchesSavedPeer(*channel);
}

bool PeerMatcher::discoveryLooksLikeSavedPeer(const std::string& address, const std::optional<std::uint32_t>& channel,
                                              const std::string& hostName) const {
    return connection.reconnectEnabled && savedPeerMatchesDiscovery(address, channel, hostName);
}

bool PeerMatcher::presenceLooksLikeSavedPeer(const std::string& address, const std::optional<std::uint32_t>& channel,
                                             const std::string& hostName) const {
    return connection.savedPeerPresenceEnabled && savedPeerMatchesDiscovery(address, channel, hostName);
}

bool PeerMatcher::reconnectLooksLikeSavedPeer(const std::string& address, const std::optional<std::uint32_t>& channel,
                                              const std::string& hostName) const {
    return connection.savedPeerReconnectEnabled && savedPeerMatchesDiscovery(address, channel, hostName);
}

}  // namespace logi::flow::cli
