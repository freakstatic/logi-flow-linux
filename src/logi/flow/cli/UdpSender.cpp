#include "logi/flow/cli/UdpSender.hpp"

#include "logi/flow/cli/SocketUtil.hpp"

namespace logi::flow::cli {

using logi::flow::lib::DiscoveryKind;
using logi::flow::lib::flowSlotFromLocalChannel;
using logi::flow::lib::hexToBytes;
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
    const auto frame = codec.value().discoveryFrame(DiscoveryKind::Initiate, {}, flowSlotFromLocalChannel(localChannel),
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
    const auto frame =
        codec.value().discoveryFrame(DiscoveryKind::Beacon, localHostName, flowSlotFromLocalChannel(localChannel),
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
    const auto frame =
        codec.value().discoveryFrame(DiscoveryKind::Ping, localHostName, flowSlotFromLocalChannel(localChannel),
                                     bootstrapKeyId, bootstrapKey, presenceFlag, randomLength);
    if (!frame) {
        error = frame.error().message();
        return;
    }
    sendUdpPayload(address, port, frame.value());
}

void UdpSender::sendBroadcastPresenceTo(const std::string& address, std::uint16_t port) {
    for (const auto& transmission : lib::discoveryPresencePlan())
        sendDiscoveryTransmission(address, port, transmission);
}

void UdpSender::sendDiscoveryReplyTo(const std::string& address, std::uint16_t rxPort, bool includeDirectedPeerReply) {
    for (const auto& transmission :
         lib::discoveryReplyPlan(rxPort == cli::kFlowPeerDiscoveryPort, includeDirectedPeerReply)) {
        const auto& destination = transmission.route == lib::DiscoveryRoute::Broadcast ? broadcastAddress : address;
        const auto port = transmission.route == lib::DiscoveryRoute::RequesterDirected ? cli::kFlowPeerDiscoveryPort
                                                                                       : cli::kFlowDiscoveryPort;
        sendDiscoveryTransmission(destination, port, transmission);
    }
}

void UdpSender::sendDiscoveryTransmission(const std::string& address, std::uint16_t port,
                                          const lib::DiscoveryTransmission& transmission) {
    switch (transmission.kind) {
        case DiscoveryKind::Initiate:
            sendDiscoveryTo(address, port, transmission.presenceFlag, transmission.padding);
            break;
        case DiscoveryKind::Beacon:
            sendBeaconTo(address, port, transmission.presenceFlag, transmission.padding,
                         hexToBytes(std::string(transmission.beaconTail)));
            break;
        case DiscoveryKind::Ping:
            sendPingTo(address, port, transmission.presenceFlag, transmission.padding);
            break;
    }
}

}
