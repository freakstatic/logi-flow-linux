#include "logi/flow/cli/ScanRunner.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/CliServeConfig.hpp"
#include "logi/flow/cli/SocketUtil.hpp"

namespace logi::flow::cli {

PendingControlReply ScanRunner::begin(int scanMs, bool active, bool debug, Clock::time_point now) {
    std::erase_if(scans, [](const auto& scan) { return scan.expired(); });
    auto scan = std::make_shared<Scan>();
    scan->deadline = now + std::chrono::milliseconds(scanMs);
    scans.push_back(scan);
    if (active) {
        const auto frame =
            lib::makeDiscoveryFrame(static_cast<std::uint32_t>(localChannel), bootstrapKeyId, bootstrapKey, &error);
        if (!frame.empty()) {
            for (int i = 0; i < 3; ++i) {
                static_cast<void>(writeUdpDatagram(frame, broadcastAddress, kFlowDiscoveryPort));
                if (!peerAddress.empty())
                    static_cast<void>(writeUdpDatagram(frame, peerAddress, kFlowDiscoveryPort));
            }
        }
    }
    return {
        .expiresAt = scan->deadline + std::chrono::seconds(2),
        .poll = [scan, debug](Clock::time_point time) -> std::optional<Bytes> {
            if (time < scan->deadline)
                return std::nullopt;
            return peersControlReply(scan->peers, debug);
        },
    };
}

void ScanRunner::observe(const UdpDatagram& datagram, std::uint16_t port, const lib::DiscoveryObservation& observation,
                         Clock::time_point now) {
    // The original daemon scan reports only broadcast-discovery observations.
    if (port != kFlowDiscoveryPort || datagram.senderAddress.empty() || localIps.contains(datagram.senderAddress))
        return;
    if (observation.packetClass == "InitiateDiscoveryPacket" && adState.advertisingActive(daemonStart))
        return;
    std::erase_if(scans, [](const auto& scan) { return scan.expired(); });
    for (const auto& weak : scans) {
        const auto scan = weak.lock();
        if (!scan || now >= scan->deadline)
            continue;
        auto id = datagram.senderAddress + "|" + observation.hostName + "|" + observation.packetClass;
        if (scan->seen.size() >= 1024 || !scan->seen.insert(std::move(id)).second)
            continue;
        scan->peers.push_back({.address = datagram.senderAddress,
                               .port = datagram.senderPort,
                               .hostName = observation.hostName,
                               .flowChannel = observation.flowChannel,
                               .packetClass = observation.packetClass,
                               .keyId = lib::bytesToHex(observation.keyId),
                               .packetSize = static_cast<int>(datagram.data.size())});
    }
}

}  // namespace logi::flow::cli
