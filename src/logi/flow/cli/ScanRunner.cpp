
#include "logi/flow/cli/ScanRunner.hpp"

#include "logi/flow/cli/CliCommon.hpp"       // elapsedMs
#include "logi/flow/cli/CliServeConfig.hpp"  // kFlowDiscoveryPort
#include "logi/flow/cli/SocketUtil.hpp"  // cli::recvUdpDatagram, cli::writeUdpDatagram, cli::UdpDatagram, fdReadable

namespace logi::flow::cli {

using logi::flow::lib::makeDiscoveryFrame;
using logi::flow::lib::parseDiscoveryDatagram;

namespace {
// Daemon-local timeouts (ms) used only by ScanRunner.
constexpr std::int64_t kScanFromDaemonPollMinMs = 50;
constexpr std::int64_t kScanFromDaemonPollMaxMs = 250;
constexpr std::uint16_t kDiscoveryPort = logi::flow::cli::kFlowDiscoveryPort;
}  // namespace

std::vector<logi::flow::cli::Peer> ScanRunner::scan(int scanMs, bool active) {
    std::vector<logi::flow::cli::Peer> peers;
    std::set<std::string> seen;
    if (active) {
        const Bytes frame =
            makeDiscoveryFrame(static_cast<std::uint32_t>(localChannel), bootstrapKeyId, bootstrapKey, &error);
        if (!frame.empty())
            for (int i = 0; i < 3; ++i) {
                static_cast<void>(logi::flow::cli::writeUdpDatagram(frame, broadcastAddress, kDiscoveryPort));
                if (!peerAddress.empty())
                    static_cast<void>(logi::flow::cli::writeUdpDatagram(frame, peerAddress, kDiscoveryPort));
            }
    }
    auto st = logi::flow::cli::Clock::now();
    while (logi::flow::cli::elapsedMs(st) < scanMs) {
        int wait = std::min(static_cast<int>(kScanFromDaemonPollMaxMs),
                            std::max(static_cast<int>(kScanFromDaemonPollMinMs),
                                     scanMs - static_cast<int>(logi::flow::cli::elapsedMs(st))));
        if (udpFd >= 0 && !logi::flow::cli::fdReadable(udpFd, wait))
            continue;
        logi::flow::cli::UdpDatagram dg;
        while (udpFd >= 0 && logi::flow::cli::recvUdpDatagram(udpFd, &dg)) {
            if (dg.senderAddress.empty() || localIps.contains(dg.senderAddress))
                continue;
            const auto observation = parseDiscoveryDatagram(dg.data, bootstrapKeyId, bootstrapKey);
            if (!observation)
                continue;
            if (observation->packetClass == "InitiateDiscoveryPacket" && adState.advertisingActive(daemonStart))
                continue;
            logi::flow::cli::Peer peer{.address = dg.senderAddress,
                                       .port = dg.senderPort,
                                       .hostName = observation->hostName,
                                       .flowChannel = observation->flowChannel,
                                       .packetClass = observation->packetClass,
                                       .keyId = bytesToHex(observation->keyId),
                                       .packetSize = static_cast<int>(dg.data.size())};
            std::string id = peer.address + "|" + peer.hostName + "|" + peer.packetClass;
            if (seen.insert(id).second)
                peers.push_back(peer);
        }
    }
    return peers;
}

}  // namespace logi::flow::cli
