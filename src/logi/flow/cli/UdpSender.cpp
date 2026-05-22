
#include "logi/flow/cli/UdpSender.hpp"

#include "logi/flow/cli/SocketUtil.hpp"  // writeUdpDatagram

namespace logi::flow::cli {

using logi::flow::lib::hexToBytes;
using logi::flow::lib::kBeaconPad;
using logi::flow::lib::kBeaconTailBroadcast;
using logi::flow::lib::kBeaconTailDirected;
using logi::flow::lib::kDiscoveryPad;
using logi::flow::lib::kDiscoveryReplyBroadcastBeaconPad;
using logi::flow::lib::kDiscoveryReplyBroadcastPingPad;
using logi::flow::lib::kDiscoveryReplyDirectedBeaconPad;
using logi::flow::lib::kDiscoveryReplyDirectedPingPad;
using logi::flow::lib::kDiscoveryReplyPeerBeaconPad;
using logi::flow::lib::kDiscoveryReplyPeerDiscoveryPad;
using logi::flow::lib::kPingPad;
using logi::flow::lib::flowSlotFromLocalChannel;
using logi::flow::lib::makeBeaconFrame;
using logi::flow::lib::makeDiscoveryFrame;
using logi::flow::lib::makePingFrame;

void UdpSender::sendUdpPayload(const std::string& address, std::uint16_t port, const Bytes& frame) {
    if (!localChannel.has_value())
        return;
    if (frame.empty())
        return;
    (void)cli::writeUdpDatagram(frame, address, port);
}

void UdpSender::sendDiscoveryTo(const std::string& address, std::uint16_t port, std::uint8_t presenceFlag,
                                int randomLength) {
    if (!localChannel.has_value())
        return;
    sendUdpPayload(address, port,
                   makeDiscoveryFrame(flowSlotFromLocalChannel(std::uint32_t(localChannel.value())), bootstrapKeyId,
                                      bootstrapKey, &error, presenceFlag, randomLength));
}

void UdpSender::sendBeaconTo(const std::string& address, std::uint16_t port, std::uint8_t presenceFlag,
                             int randomLength, const Bytes& tail) {
    if (!localChannel.has_value())
        return;
    sendUdpPayload(address, port,
                   makeBeaconFrame(localHostName, flowSlotFromLocalChannel(std::uint32_t(localChannel.value())),
                                   bootstrapKeyId, bootstrapKey, &error, presenceFlag, randomLength, tail));
}

void UdpSender::sendPingTo(const std::string& address, std::uint16_t port, std::uint8_t presenceFlag,
                           int randomLength) {
    if (!localChannel.has_value())
        return;
    sendUdpPayload(address, port,
                   makePingFrame(localHostName, flowSlotFromLocalChannel(std::uint32_t(localChannel.value())),
                                 bootstrapKeyId, bootstrapKey, &error, presenceFlag, randomLength));
}

void UdpSender::sendBroadcastPresenceTo(const std::string& address, std::uint16_t port) {
    sendDiscoveryTo(address, port, 1, kDiscoveryPad);
    sendBeaconTo(address, port, 1, kBeaconPad, hexToBytes(std::string(kBeaconTailBroadcast)));
}

void UdpSender::sendDiscoveryReplyTo(const std::string& address, std::uint16_t rxPort, bool includeDirectedPeerReply) {
    if (!localChannel.has_value())
        return;
    if (rxPort == cli::kFlowPeerDiscoveryPort) {
        // Official clients only answer directed discovery with Beacon/Ping on 59871.
        sendBeaconTo(address, cli::kFlowPeerDiscoveryPort, 1, kDiscoveryReplyDirectedBeaconPad,
                     hexToBytes(std::string(kBeaconTailDirected)));
        sendPingTo(address, cli::kFlowPeerDiscoveryPort, 1, kDiscoveryReplyDirectedPingPad);
        return;
    }
    // When a peer searches by broadcast, answer like Windows: broadcast our
    // Beacon on 59870 and unicast Ping to the peer on 59870.
    sendBeaconTo(broadcastAddress, cli::kFlowDiscoveryPort, 1, kDiscoveryReplyBroadcastBeaconPad,
                 hexToBytes(std::string(kBeaconTailBroadcast)));
    sendPingTo(address, cli::kFlowDiscoveryPort, 1, kDiscoveryReplyBroadcastPingPad);
    if (includeDirectedPeerReply) {
        sendDiscoveryTo(address, cli::kFlowPeerDiscoveryPort, 1, kDiscoveryReplyPeerDiscoveryPad);
        sendBeaconTo(address, cli::kFlowPeerDiscoveryPort, 1, kDiscoveryReplyPeerBeaconPad,
                     hexToBytes(std::string(kBeaconTailDirected)));
    }
}

}  // namespace logi::flow::cli
