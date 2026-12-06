#pragma once

#include "logi/flow/cli/CliServeConfig.hpp"
#include "logi/flow/cli/CliTypes.hpp"
#include "logi/flow/lib/FlowProtocol.hpp"
#include "logi/flow/lib/protocol/ProtocolContext.hpp"

#include <cstdint>
#include <string>

namespace logi::flow::cli {

struct UdpSender {
    const std::uint32_t& localChannel;
    const Bytes& bootstrapKeyId;
    const Bytes& bootstrapKey;
    std::string& error;
    const std::string& localHostName;
    const std::string& broadcastAddress;
    lib::ProtocolIdentity protocolIdentity{lib::defaultDeviceIdentity(), {}};

    void sendUdpPayload(const std::string& address, std::uint16_t port, const Bytes& frame);

    void sendDiscoveryTo(const std::string& address, std::uint16_t port = cli::kFlowDiscoveryPort,
                         std::uint8_t presenceFlag = 0, int randomLength = logi::flow::lib::kDiscoveryPad);

    void sendBeaconTo(
        const std::string& address, std::uint16_t port = cli::kFlowDiscoveryPort, std::uint8_t presenceFlag = 0,
        int randomLength = logi::flow::lib::kBeaconPad,
        const Bytes& tail = logi::flow::lib::hexToBytes(std::string(logi::flow::lib::kBeaconTailBroadcast)));

    void sendPingTo(const std::string& address, std::uint16_t port = cli::kFlowDiscoveryPort,
                    std::uint8_t presenceFlag = 0, int randomLength = logi::flow::lib::kPingPad);

    void sendBroadcastPresenceTo(const std::string& address, std::uint16_t port = cli::kFlowDiscoveryPort);

    void sendDiscoveryReplyTo(const std::string& address, std::uint16_t rxPort, bool includeDirectedPeerReply = false);

private:
    void sendDiscoveryTransmission(const std::string& address, std::uint16_t port,
                                   const lib::DiscoveryTransmission& transmission);
};

}
