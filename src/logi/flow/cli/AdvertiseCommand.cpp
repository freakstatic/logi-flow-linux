#include "logi/flow/cli/AdvertiseCommand.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/SocketUtil.hpp"

#include <algorithm>
#include <ostream>

namespace logi::flow::cli {
namespace {
constexpr std::int64_t kPairAdvertiseDiscoveryPreferMs = 3000;
}

std::optional<AdvertiseRequest> parseAdvertiseRequest(const Args& tokens, Bytes* error) {
    if (error)
        error->clear();
    AdvertiseRequest request;
    request.peerAddress = tokenValue(tokens, "peer");
    request.forcePair = std::find(tokens.begin(), tokens.end(), "pair") != tokens.end();
    request.postRemove = std::find(tokens.begin(), tokens.end(), "after-remove") != tokens.end() ||
                         std::find(tokens.begin(), tokens.end(), "post-remove") != tokens.end();
    if (std::find(tokens.begin(), tokens.end(), "stop") != tokens.end()) {
        request.mode = AdvertiseMode::Stop;
        return request;
    }
    const auto secondsValue = tokenValue(tokens, "seconds");
    const auto msValue = tokenValue(tokens, "ms");
    bool valueOk = true;
    if (!msValue.empty()) {
        const auto value = parseInt(msValue);
        valueOk = value.has_value();
        if (value)
            request.durationMs = *value;
    } else if (!secondsValue.empty()) {
        const auto value = parseDouble(secondsValue);
        valueOk = value && *value > 0.0 && *value <= 600.0;
        if (valueOk)
            request.durationMs = static_cast<int>(*value * 1000.0);
    }
    const auto fail = [&](const char* reply) -> std::optional<AdvertiseRequest> {
        if (error)
            *error = reply;
        return std::nullopt;
    };
    if (!request.peerAddress.empty() && !validIpOrAny(request.peerAddress))
        return fail("error invalid advertise peer address\n");
    if (!valueOk || request.durationMs <= 0 || request.durationMs > 600000)
        return fail("error invalid advertise duration; use seconds/ms up to 600s\n");
    return request;
}

void AdvertiseCommandPolicy::broadcastPresence() const {
    if (adState.advertisingActive(daemonStart)) {
        if (!peerAddress.empty())
            sendPresence(peerAddress);
        if (!connection.advertisePeerAddress.empty())
            sendPresence(connection.advertisePeerAddress);
        sendPresence(broadcastAddress);
    }
}

Bytes AdvertiseCommandPolicy::apply(const AdvertiseRequest& request) {
    if (request.mode == AdvertiseMode::Stop) {
        adState.untilMs = 0;
        adState.pairAdvertise = false;
        adState.pairOutboundAttempted = false;
        adState.pairAdvertiseAfterRemove = false;
        adState.pairAdvertiseDiscoveryOnlyUntilMs = 0;
        connection.savedPeerPresenceEnabled = connection.reconnectEnabled;
        connection.savedPeerReconnectEnabled = connection.reconnectEnabled;
        connection.advertisePeerAddress.clear();
        connection.pendingOutboundPeer.clear();
        connection.queuedSavedPeerOutbound = false;
        adState.pingedBeaconSources.clear();
        return "ok advertising=0 pairing=0 advertiseRemainingMs=0\n";
    }
    adState.untilMs = elapsedMs(daemonStart) + request.durationMs;
    adState.pairOutboundAttempted = false;
    adState.pingedBeaconSources.clear();
    adState.clearRemovePendingGuard("explicit advertise", daemonStart, removeGuardFile, out);
    // A daemon started with --peer filters discovery to that address, so the
    // discovery-driven queue deliberately won't choose a pairing target. Seed
    // the outbound attempt here, just as for an explicit control peer address.
    const auto pairingTarget = request.peerAddress.empty() ? peerAddress : request.peerAddress;
    const bool pairInsteadOfSavedReconnect = request.forcePair || request.postRemove || (peerState.valid && noReconnect);
    if (pairInsteadOfSavedReconnect) {
        if (peerState.valid) {
            out << (request.forcePair ? "forcing" : "starting") << " pairing advertise; clearing saved peer "
                << peerState.peerHostName << "@" << peerState.peerAddress << "\n";
        }
        if (!removeStateFile(stateFile))
            out << "warning: failed to remove peer state " << stateFile << "\n";
        if (!removeStateFile(lastPeerFile))
            out << "warning: failed to remove last-peer state " << lastPeerFile << "\n";
        PersistedPeerState resetState;
        resetState.localHostName = peerState.localHostName;
        resetState.localChannel = static_cast<std::uint32_t>(localChannel);
        peerState = resetState;
        connection.savedPeerPresenceEnabled = false;
        connection.savedPeerReconnectEnabled = false;
        connection.reconnectEnabled = false;
        connection.queuedSavedPeerOutbound = false;
        adState.pairAdvertise = true;
        adState.pairAdvertiseAfterRemove = request.postRemove;
        connection.advertisePeerAddress = request.peerAddress;
        connection.pendingOutboundPeer = pairingTarget;
        if (adState.pairAdvertiseAfterRemove && pairingTarget.empty()) {
            adState.pairAdvertiseDiscoveryOnlyUntilMs = std::min<std::int64_t>(
                adState.untilMs, elapsedMs(daemonStart) + kPairAdvertiseDiscoveryPreferMs);
            out << "pairing advertise is using post-remove handshake mode from control flag\n";
            out << "pairing advertise after remove will briefly prefer InitiateDiscovery before beacon "
                   "fallback\n";
        } else {
            adState.pairAdvertiseDiscoveryOnlyUntilMs = 0;
        }
        broadcastPresence();
        return "ok advertising=1 pairing=1 forcePair=" + std::string(request.forcePair ? "1" : "0") +
               " postRemove=" + std::string(adState.pairAdvertiseAfterRemove ? "1" : "0") +
               " advertiseRemainingMs=" + std::to_string(adState.advertiseRemainingMs(daemonStart)) +
               (connection.advertisePeerAddress.empty() ? std::string{} : " peer=" + connection.advertisePeerAddress) + "\n";
    }
    if (peerState.valid) {
        adState.pairAdvertise = false;
        adState.pairAdvertiseAfterRemove = false;
        adState.pairAdvertiseDiscoveryOnlyUntilMs = 0;
        connection.savedPeerPresenceEnabled = true;
        connection.savedPeerReconnectEnabled = !noReconnect;
        connection.advertisePeerAddress.clear();
        if (connection.savedPeerReconnectEnabled && !peerState.peerAddress.empty() && connection.pendingOutboundPeer.empty()) {
            connection.pendingOutboundPeer = peerState.peerAddress;
            connection.queuedSavedPeerOutbound = true;
            out << "queued saved-peer reconnect to " << peerState.peerAddress << " after advertise\n";
        }
        broadcastPresence();
        return "ok advertising=1 pairing=0 presence=1 reconnect=" +
               std::string(connection.savedPeerReconnectEnabled ? "1" : "0") +
               " advertiseRemainingMs=" + std::to_string(adState.advertiseRemainingMs(daemonStart)) +
               " peer=" + peerState.peerAddress + "\n";
    }
    adState.pairAdvertise = true;
    connection.savedPeerPresenceEnabled = false;
    connection.savedPeerReconnectEnabled = false;
    connection.reconnectEnabled = false;
    connection.queuedSavedPeerOutbound = false;
    connection.advertisePeerAddress = request.peerAddress;
    connection.pendingOutboundPeer = pairingTarget;
    adState.pairAdvertiseAfterRemove = request.postRemove;
    if (adState.pairAdvertiseAfterRemove)
        out << "pairing advertise is using post-remove handshake mode from control flag\n";
    if (adState.pairAdvertiseAfterRemove && pairingTarget.empty()) {
        adState.pairAdvertiseDiscoveryOnlyUntilMs = std::min<std::int64_t>(
            adState.untilMs, elapsedMs(daemonStart) + kPairAdvertiseDiscoveryPreferMs);
        out << "pairing advertise after remove will briefly prefer InitiateDiscovery before beacon fallback\n";
    } else {
        adState.pairAdvertiseDiscoveryOnlyUntilMs = 0;
    }
    broadcastPresence();
    return "ok advertising=1 pairing=1 postRemove=" + std::string(adState.pairAdvertiseAfterRemove ? "1" : "0") +
           " advertiseRemainingMs=" + std::to_string(adState.advertiseRemainingMs(daemonStart)) +
           (connection.advertisePeerAddress.empty() ? std::string{} : " peer=" + connection.advertisePeerAddress) + "\n";
}

}  // namespace logi::flow::cli
