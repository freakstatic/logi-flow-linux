
#include "logi/flow/cli/DiscoveryProcessor.hpp"

#include "logi/flow/cli/CliCommon.hpp"   // elapsedMs, startsWith, kFlowDiscoveryPort, kFlowPeerDiscoveryPort
#include "logi/flow/cli/SocketUtil.hpp"  // recvUdpDatagram

namespace logi::flow::cli {

using logi::flow::lib::decryptAesGcm;
using logi::flow::lib::extractDiscoveryFlowChannel;
using logi::flow::lib::extractPeerHostName;
using logi::flow::lib::flowSlotFromLocalChannel;
using logi::flow::lib::nextFlowChannel;
using logi::flow::lib::parseFarsPacket;
using logi::flow::lib::parseMarconiFrame;
using logi::flow::lib::plaintextPacketOffset;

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
        while (logi::flow::cli::recvUdpDatagram(fd, &dg)) {
            if (dg.senderAddress.empty() || localIps.contains(dg.senderAddress))
                continue;
            std::string udpClass;
            std::optional<std::uint32_t> senderFlowChannel;
            std::string discoveredHostName;
            Frame udpFrame;
            Bytes udpPlaintext;
            Bytes udpPayload;
            if (parseMarconiFrame(dg.data, &udpFrame, nullptr) && udpFrame.keyId == bootstrapKeyId &&
                decryptAesGcm(udpFrame, bootstrapKey, &udpPlaintext, nullptr)) {
                const auto offset = plaintextPacketOffset(udpPlaintext);
                Bytes body =
                    offset.has_value() ? udpPlaintext.substr(static_cast<std::size_t>(offset.value())) : udpPlaintext;
                (void)parseFarsPacket(body, &udpClass, &udpPayload);
                discoveredHostName = extractPeerHostName(udpPlaintext);
                if (udpClass == "InitiateDiscoveryPacket") {
                    senderFlowChannel = extractDiscoveryFlowChannel(udpPayload);
                    if (senderFlowChannel.has_value()) {
                        occupiedChannels.insert(senderFlowChannel.value());
                        udpClass += " senderFlowChannel=" + std::to_string(senderFlowChannel.value());
                    }
                    if (autoFlowChannel && !localChannel.has_value() && senderFlowChannel.has_value()) {
                        localChannel = int(nextFlowChannel(senderFlowChannel.value()));
                        out << "auto selected flowChannel=" << localChannel.value()
                            << " from senderFlowChannel=" << senderFlowChannel.value() << "\n";
                    }
                }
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
                    if (adState.advertisingActive(daemonStart) && pendingOutboundPeer.empty() &&
                        (peerAddress.empty() || dg.senderAddress == peerAddress) && reconnectEnabled &&
                        !adState.pairingAdvertiseActive(daemonStart)) {
                        pendingOutboundPeer = dg.senderAddress;
                        out << "queued outbound to " << dg.senderAddress << " after discovery\n";
                    }
                }
            } else if (udpClass == "BeaconPacket") {
                saw = true;
                std::string src = dg.senderAddress;
                auto beaconCh = extractDiscoveryFlowChannel(udpPayload);
                out << "udp BeaconPacket on :" << rxPort << " from " << src
                    << (beaconCh.has_value() ? " flowChannel=" + std::to_string(beaconCh.value()) : "") << "\n";
                if (beaconCh.has_value()) {
                    occupiedChannels.insert(beaconCh.value());
                    if (autoFlowChannel && !flowChannelFromHid && localChannel.has_value() && !peerState.valid &&
                        flowSlotFromLocalChannel(std::uint32_t(localChannel.value())) == beaconCh.value() &&
                        src != peerState.peerAddress && src != peerAddress) {
                        int old = localChannel.value();
                        for (int i = 1; i <= 3; ++i) {
                            std::uint32_t cand = nextFlowChannel(std::uint32_t(
                                old + i - 1 > 3 ? std::uint32_t(old + i - 1 - 3) : std::uint32_t(old + i - 1)));
                            if (!occupiedChannels.count(cand)) {
                                localChannel = int(cand);
                                break;
                            }
                        }
                        if (localChannel.value() != old) {
                            out << "beacon conflict: " << src << " on flowChannel=" << beaconCh.value()
                                << " bumped localChannel from " << old << " to " << localChannel.value()
                                << " flowSlot="
                                << flowSlotFromLocalChannel(std::uint32_t(localChannel.value())) << "\n";
                            peerState.localChannel = std::uint32_t(localChannel.value());
                            if (peerState.valid)
                                saveKnownPeerState(peerState);
                            out.flush();
                        }
                    }
                }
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
                auto pingCh = extractDiscoveryFlowChannel(udpPayload);
                out << "udp PingPacket on :" << rxPort << " from " << src
                    << (pingCh ? " flowChannel=" + std::to_string(*pingCh) : "") << "\n";
                if (pingCh)
                    occupiedChannels.insert(*pingCh);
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
