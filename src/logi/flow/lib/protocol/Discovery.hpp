#pragma once

#include "logi/flow/lib/protocol/MarconiCrypto.hpp"

#include <string_view>

namespace logi::flow::lib {

enum class DiscoveryKind {
    Initiate,
    Beacon,
    Ping
};

inline constexpr int kDiscoveryPad = 95;
inline constexpr int kBeaconPad = 79;
inline constexpr int kPingPad = 80;
inline constexpr int kDiscoveryReplyBroadcastBeaconPad = 44;
inline constexpr int kDiscoveryReplyBroadcastPingPad = 38;
inline constexpr int kDiscoveryReplyDirectedBeaconPad = 40;
inline constexpr int kDiscoveryReplyDirectedPingPad = 62;
inline constexpr int kDiscoveryReplyPeerDiscoveryPad = 20;
inline constexpr int kDiscoveryReplyPeerBeaconPad = 29;
inline constexpr std::string_view kBeaconTailBroadcast = "e9de";
inline constexpr std::string_view kBeaconTailDirected = "e9df";

struct DiscoveryObservation {
    Bytes keyId;
    std::string packetClass;
    std::string hostName;
    std::optional<std::uint32_t> flowChannel;
};

[[nodiscard]] std::optional<std::uint32_t> extractDiscoveryFlowChannel(const Bytes& payload);
[[nodiscard]] std::optional<DiscoveryObservation> parseDiscoveryDatagram(const Bytes& datagram,
                                                                         const Bytes& bootstrapKeyId,
                                                                         const Bytes& bootstrapKey);

}
