
#include "logi/flow/cli/DiscoveryProcessor.hpp"

#include "logi/flow/cli/CliCommon.hpp"   // elapsedMs, startsWith, kFlowDiscoveryPort, kFlowPeerDiscoveryPort
#include "logi/flow/cli/SocketUtil.hpp"  // recvUdpDatagram

namespace logi::flow::cli {

using logi::flow::lib::parseDiscoveryDatagram;

namespace {
constexpr std::uint16_t kDiscoveryPort = logi::flow::cli::kFlowDiscoveryPort;
constexpr std::uint16_t kPeerDiscoveryPort = logi::flow::cli::kFlowPeerDiscoveryPort;
}  // namespace

void DiscoveryProcessor::drain() {
    bool saw = false;
    for (auto [fd, rxPort] : {std::pair<int, std::uint16_t>{udpFd, kDiscoveryPort}, {udpPeerFd, kPeerDiscoveryPort}}) {
        if (fd < 0)
            continue;
        logi::flow::cli::UdpDatagram dg;
        // Bound work under continuous UDP traffic so control/TCP servicing gets a turn.
        for (unsigned budget = 0; budget < 64 && recvUdpDatagram(fd, &dg); ++budget) {
            if (dg.senderAddress.empty() || localIps.contains(dg.senderAddress))
                continue;
            std::string udpClass;
            std::optional<std::uint32_t> senderFlowChannel;
            std::string discoveredHostName;
            if (const auto observation = parseDiscoveryDatagram(dg.data, bootstrapKeyId, bootstrapKey)) {
                if (observed)
                    observed(dg, rxPort, *observation);
                udpClass = observation->packetClass;
                discoveredHostName = observation->hostName;
                senderFlowChannel = observation->flowChannel;
                if (udpClass == "InitiateDiscoveryPacket" && senderFlowChannel.has_value())
                    udpClass += " senderFlowChannel=" + std::to_string(senderFlowChannel.value());
            }
            if (logi::flow::cli::startsWith(udpClass, "InitiateDiscoveryPacket")) {
                saw = true;
                std::string src = dg.senderAddress + ":" + std::to_string(dg.senderPort);
                out << "udp " << udpClass << " on :" << rxPort << " from " << src << "\n";
                if (shouldAnswerInitiateDiscovery(dg.senderAddress, senderFlowChannel, discoveredHostName)) {
                    const bool includeDirectedPeerReply =
                        rxPort == kDiscoveryPort &&
                        (matcher.presenceLooksLikeSavedPeer(dg.senderAddress, senderFlowChannel, discoveredHostName) ||
                         adState.pairAdvertiseAfterRemove);
                    udp.sendDiscoveryReplyTo(dg.senderAddress, rxPort, includeDirectedPeerReply);
                    out << "sent discovery reply to " << dg.senderAddress << " via "
                        << (rxPort == kPeerDiscoveryPort
                                ? "directed 59871"
                                : (includeDirectedPeerReply ? "broadcast/ping 59870 + directed 59871"
                                                            : "broadcast/ping 59870"))
                        << "\n";
                    refreshPeerAddressFromDiscovery(dg.senderAddress, senderFlowChannel, discoveredHostName,
                                                    "discovery");
                    if (adState.pairingAdvertiseActive(daemonStart)) {
                        outQueue.queuePairingOutbound(dg.senderAddress, "discovery");
                    } else {
                        outQueue.queueSavedPeerOutbound(dg.senderAddress, senderFlowChannel, discoveredHostName,
                                                        "discovery");
                    }
                    if (adState.advertisingActive(daemonStart) && connection.pendingOutboundPeer.empty() &&
                        (peerAddress.empty() || dg.senderAddress == peerAddress) && connection.reconnectEnabled &&
                        !adState.pairingAdvertiseActive(daemonStart)) {
                        connection.pendingOutboundPeer = dg.senderAddress;
                        out << "queued outbound to " << dg.senderAddress << " after discovery\n";
                    }
                }
            } else if (udpClass == "BeaconPacket") {
                saw = true;
                std::string src = dg.senderAddress;
                auto beaconCh = senderFlowChannel;
                out << "udp BeaconPacket on :" << rxPort << " from " << src
                    << (beaconCh.has_value() ? " flowChannel=" + std::to_string(beaconCh.value()) : "") << "\n";
                const bool shouldAnswerDirectedPeerBeacon =
                    rxPort == kPeerDiscoveryPort &&
                    matcher.presenceLooksLikeSavedPeer(dg.senderAddress, beaconCh, discoveredHostName);
                if (shouldAnswerBeacon(dg.senderAddress, beaconCh, discoveredHostName) ||
                    shouldAnswerDirectedPeerBeacon) {
                    udp.sendDiscoveryReplyTo(dg.senderAddress, rxPort);
                    out << "sent beacon reply to " << dg.senderAddress << " via "
                        << (rxPort == kPeerDiscoveryPort ? "directed 59871" : "broadcast/ping 59870") << "\n";
                    refreshPeerAddressFromDiscovery(dg.senderAddress, beaconCh, discoveredHostName, "beacon");
                    if (adState.pairingAdvertiseActive(daemonStart)) {
                        outQueue.queuePairingOutbound(dg.senderAddress, "beacon");
                    } else {
                        outQueue.queueSavedPeerOutbound(dg.senderAddress, beaconCh, discoveredHostName, "beacon");
                    }
                }
            } else if (udpClass == "PingPacket") {
                saw = true;
                std::string src = dg.senderAddress;
                auto pingCh = senderFlowChannel;
                out << "udp PingPacket on :" << rxPort << " from " << src
                    << (pingCh ? " flowChannel=" + std::to_string(*pingCh) : "") << "\n";
                refreshPeerAddressFromDiscovery(dg.senderAddress, pingCh, discoveredHostName, "ping");
                if (adState.pairingAdvertiseActive(daemonStart) && adState.pairAdvertiseAfterRemove &&
                    peerAddress.empty()) {
                    outQueue.queuePairingOutbound(dg.senderAddress, "ping");
                } else {
                    outQueue.queueSavedPeerOutbound(dg.senderAddress, pingCh, discoveredHostName, "ping");
                }
            }
        }
    }
    if (saw)
        out.flush();
}

}  // namespace logi::flow::cli
