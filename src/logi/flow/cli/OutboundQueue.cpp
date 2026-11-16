
#include "logi/flow/cli/OutboundQueue.hpp"

#include "logi/flow/cli/CliCommon.hpp"

#include <string_view>

namespace logi::flow::cli {

void OutboundQueue::queueSavedPeerOutbound(const std::string& address, const std::optional<std::uint32_t>& channel,
                                           const std::string& hostName, const char* source) {
    if (outboundSessionActive)
        return;
    if (connection.queuedSavedPeerOutbound || !connection.pendingOutboundPeer.empty())
        return;
    if (!matcher.reconnectLooksLikeSavedPeer(address, channel, hostName))
        return;
    if (logi::flow::cli::elapsedMs(daemonStart) - connection.lastSavedPeerOutboundMs < 5000)
        return;
    connection.pendingOutboundPeer = address;
    connection.queuedSavedPeerOutbound = true;
    out << "queued guarded outbound to " << address << " after " << source << "\n";
}

void OutboundQueue::queuePairingOutbound(const std::string& address, const char* source) {
    if (!adState.pairingAdvertiseActive(daemonStart) || peerState.valid || !peerAddress.empty() ||
        !connection.pendingOutboundPeer.empty() || address.empty())
        return;
    const bool sourceIsDiscovery = std::string_view(source) == std::string_view("discovery");
    const bool sourceIsPingAfterRemove =
        adState.pairAdvertiseAfterRemove && std::string_view(source) == std::string_view("ping");
    if (logi::flow::cli::elapsedMs(daemonStart) < adState.pairAfterRemoveDiscoveryOnlyUntilMs && !sourceIsDiscovery) {
        if (!adState.loggedPairAfterRemoveWait) {
            out << "pairing after remove-from-flow is waiting for InitiateDiscovery; ignored " << source << "\n";
            adState.loggedPairAfterRemoveWait = true;
        }
        return;
    }
    if (logi::flow::cli::elapsedMs(daemonStart) < adState.pairAdvertiseDiscoveryOnlyUntilMs && !sourceIsDiscovery &&
        !sourceIsPingAfterRemove) {
        if (!adState.loggedPairAfterRemoveWait) {
            out << "pairing advertise after remove is waiting for InitiateDiscovery/Ping; ignored " << source << "\n";
            adState.loggedPairAfterRemoveWait = true;
        }
        return;
    }
    if (sourceIsDiscovery || sourceIsPingAfterRemove) {
        adState.clearRemovePendingGuard(source, daemonStart, removeGuardFile, out);
        adState.pairAdvertiseDiscoveryOnlyUntilMs = 0;
    }
    if (adState.pairOutboundAttempted)
        return;
    adState.pairOutboundAttempted = true;
    connection.pendingOutboundPeer = address;
    out << "queued pairing outbound to " << address << " after " << source << "\n";
}

}  // namespace logi::flow::cli
