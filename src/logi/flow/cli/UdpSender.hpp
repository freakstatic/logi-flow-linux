
#pragma once

#include "logi/flow/cli/CliTypes.hpp"
#include "logi/flow/cli/CliServeConfig.hpp"  // kFlowDiscoveryPort, kFlowPeerDiscoveryPort
#include "logi/flow/lib/FlowProtocol.hpp"

#include <cstdint>
#include <optional>
#include <string>

namespace logi::flow::cli {

// UDP packet sender for the outbound discovery, beacon, ping, broadcast
// presence, and discovery-reply shapes.  Callers can invoke these by
// name without knowing which plaintext builder, random pad length, or
// port to use.
//
// Senders silently drop errors and return when localChannel is empty
// (no flow channel selected yet).  All references point
// at long-lived daemon state.
struct UdpSender {
    std::optional<int>& localChannel;
    const Bytes& bootstrapKeyId;
    const Bytes& bootstrapKey;
    std::string& error;
    const std::string& localHostName;
    const std::string& broadcastAddress;

    // Ship a completed Marconi frame via writeUdpDatagram.  No-op if
    // localChannel is empty or the frame build failed upstream.
    void sendUdpPayload(const std::string& address, std::uint16_t port, const Bytes& frame);

    // Send an InitiateDiscovery-shaped packet.  presenceFlag selects
    // between discovery and presence; randomLength overrides the
    // padding length (default kDiscoveryPad).
    void sendDiscoveryTo(const std::string& address, std::uint16_t port = cli::kFlowDiscoveryPort,
                         std::uint8_t presenceFlag = 0, int randomLength = logi::flow::lib::kDiscoveryPad);

    // Send a Beacon-shaped packet.
    void sendBeaconTo(const std::string& address, std::uint16_t port = cli::kFlowDiscoveryPort,
                      std::uint8_t presenceFlag = 0, int randomLength = logi::flow::lib::kBeaconPad,
                      const Bytes& tail =
                          logi::flow::lib::hexToBytes(std::string(logi::flow::lib::kBeaconTailBroadcast)));

    // Send a Ping-shaped packet.
    void sendPingTo(const std::string& address, std::uint16_t port = cli::kFlowDiscoveryPort,
                    std::uint8_t presenceFlag = 0, int randomLength = logi::flow::lib::kPingPad);

    // Send the "I'm here on this flow slot" pair (InitiateDiscovery
    // with presence flag + Beacon with presence flag) to `address`.
    void sendBroadcastPresenceTo(const std::string& address, std::uint16_t port = cli::kFlowDiscoveryPort);

    // Reply to a discovery packet we just received.  Official clients
    // answer directed (59871) discovery with a directed Beacon/Ping,
    // and broadcast (59870) discovery with a broadcast Beacon + a
    // unicast Ping.  includeDirectedPeerReply adds a second pair
    // (InitiateDiscovery + Beacon) on 59871 to nudge pairing-mode peers.
    void sendDiscoveryReplyTo(const std::string& address, std::uint16_t rxPort, bool includeDirectedPeerReply = false);
};

}  // namespace logi::flow::cli
