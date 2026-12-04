#include "logi/flow/cli/UdpSender.hpp"

#include "logi/flow/cli/SocketUtil.hpp"

namespace logi::flow::cli {

using logi::flow::lib::DiscoveryKind;
using logi::flow::lib::flowSlotFromLocalChannel;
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
using logi::flow::lib::ProtocolContext;

void UdpSender::sendUdpPayload(const std::string& address, std::uint16_t port, const Bytes& frame) {
    if (frame.empty())
        return;
    static_cast<void>(cli::writeUdpDatagram(frame, address, port));
}

void UdpSender::sendDiscoveryTo(const std::string& address, std::uint16_t port, std::uint8_t presenceFlag,
                                int randomLength) {
    const auto codec = ProtocolContext::create(protocolIdentity);
    if (!codec) {
        error = codec.error().message();
        return;
    }
    const auto frame = codec.value().discoveryFrame(DiscoveryKind::Initiate, {},
                                                    flowSlotFromLocalChannel(static_cast<std::uint32_t>(localChannel)),
                                                    bootstrapKeyId, bootstrapKey, presenceFlag, randomLength);
    if (!frame) {
        error = frame.error().message();
        return;
    }
    sendUdpPayload(address, port, frame.value());
}

void UdpSender::sendBeaconTo(const std::string& address, std::uint16_t port, std::uint8_t presenceFlag,
                             int randomLength, const Bytes& tail) {
    const auto codec = ProtocolContext::create(protocolIdentity);
    if (!codec) {
        error = codec.error().message();
        return;
    }
    const auto frame = codec.value().discoveryFrame(DiscoveryKind::Beacon, localHostName,
                                                    flowSlotFromLocalChannel(static_cast<std::uint32_t>(localChannel)),
                                                    bootstrapKeyId, bootstrapKey, presenceFlag, randomLength, tail);
    if (!frame) {
        error = frame.error().message();
        return;
    }
    sendUdpPayload(address, port, frame.value());
}

void UdpSender::sendPingTo(const std::string& address, std::uint16_t port, std::uint8_t presenceFlag,
                           int randomLength) {
    const auto codec = ProtocolContext::create(protocolIdentity);
    if (!codec) {
        error = codec.error().message();
        return;
    }
    const auto frame = codec.value().discoveryFrame(DiscoveryKind::Ping, localHostName,
                                                    flowSlotFromLocalChannel(static_cast<std::uint32_t>(localChannel)),
                                                    bootstrapKeyId, bootstrapKey, presenceFlag, randomLength);
    if (!frame) {
        error = frame.error().message();
        return;
    }
    sendUdpPayload(address, port, frame.value());
}

void UdpSender::sendBroadcastPresenceTo(const std::string& address, std::uint16_t port) {
    sendDiscoveryTo(address, port, 1, kDiscoveryPad);
    sendBeaconTo(address, port, 1, kBeaconPad, hexToBytes(std::string(kBeaconTailBroadcast)));
}

void UdpSender::sendDiscoveryReplyTo(const std::string& address, std::uint16_t rxPort, bool includeDirectedPeerReply) {
    if (rxPort == cli::kFlowPeerDiscoveryPort) {
        sendBeaconTo(address, cli::kFlowPeerDiscoveryPort, 1, kDiscoveryReplyDirectedBeaconPad,
                     hexToBytes(std::string(kBeaconTailDirected)));
        sendPingTo(address, cli::kFlowPeerDiscoveryPort, 1, kDiscoveryReplyDirectedPingPad);
        return;
    }

    sendBeaconTo(broadcastAddress, cli::kFlowDiscoveryPort, 1, kDiscoveryReplyBroadcastBeaconPad,
                 hexToBytes(std::string(kBeaconTailBroadcast)));
    sendPingTo(address, cli::kFlowDiscoveryPort, 1, kDiscoveryReplyBroadcastPingPad);
    if (includeDirectedPeerReply) {
        sendDiscoveryTo(address, cli::kFlowPeerDiscoveryPort, 1, kDiscoveryReplyPeerDiscoveryPad);
        sendBeaconTo(address, cli::kFlowPeerDiscoveryPort, 1, kDiscoveryReplyPeerBeaconPad,
                     hexToBytes(std::string(kBeaconTailDirected)));
    }
}

}
