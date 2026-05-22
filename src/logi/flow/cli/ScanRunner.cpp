
#include "logi/flow/cli/ScanRunner.hpp"

#include "logi/flow/cli/CliCommon.hpp"       // elapsedMs
#include "logi/flow/cli/CliServeConfig.hpp"  // kFlowDiscoveryPort
#include "logi/flow/cli/SocketUtil.hpp"  // cli::recvUdpDatagram, cli::writeUdpDatagram, cli::UdpDatagram, fdReadable

namespace logi::flow::cli {

using logi::flow::lib::decryptAesGcm;
using logi::flow::lib::extractDiscoveryFlowChannel;
using logi::flow::lib::extractPeerHostName;
using logi::flow::lib::makeDiscoveryFrame;
using logi::flow::lib::nextFlowChannel;
using logi::flow::lib::parseFarsPacket;
using logi::flow::lib::parseMarconiFrame;
using logi::flow::lib::plaintextPacketOffset;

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
        const Bytes frame = makeDiscoveryFrame(
            localChannel.has_value() ? std::uint32_t(localChannel.value()) : 1u, bootstrapKeyId, bootstrapKey, &error);
        if (!frame.empty())
            for (int i = 0; i < 3; ++i) {
                (void)logi::flow::cli::writeUdpDatagram(frame, broadcastAddress, kDiscoveryPort);
                if (!peerAddress.empty())
                    (void)logi::flow::cli::writeUdpDatagram(frame, peerAddress, kDiscoveryPort);
            }
    }
    auto st = logi::flow::cli::Clock::now();
    while (logi::flow::cli::elapsedMs(st) < scanMs) {
        int wait = std::min(int(kScanFromDaemonPollMaxMs),
                            std::max(int(kScanFromDaemonPollMinMs), scanMs - int(logi::flow::cli::elapsedMs(st))));
        if (udpFd >= 0 && !logi::flow::cli::fdReadable(udpFd, wait))
            continue;
        logi::flow::cli::UdpDatagram dg;
        while (udpFd >= 0 && logi::flow::cli::recvUdpDatagram(udpFd, &dg)) {
            if (dg.senderAddress.empty() || localIps.contains(dg.senderAddress))
                continue;
            Frame frame;
            if (!parseMarconiFrame(dg.data, &frame, nullptr))
                continue;
            Bytes plaintext;
            if (!decryptAesGcm(frame, bootstrapKey, &plaintext, nullptr))
                continue;
            std::string klass;
            Bytes payload;
            const auto offset = plaintextPacketOffset(plaintext);
            Bytes body = offset.has_value() ? plaintext.substr(static_cast<std::size_t>(offset.value())) : plaintext;
            if (!parseFarsPacket(body, &klass, &payload) || klass.empty())
                continue;
            if (klass == "InitiateDiscoveryPacket" && adState.advertisingActive(daemonStart)) {
                if (autoFlowChannel && !localChannel.has_value())
                    if (auto ch = extractDiscoveryFlowChannel(payload))
                        localChannel = int(nextFlowChannel(*ch));
                continue;
            }
            logi::flow::cli::Peer peer{.address = dg.senderAddress,
                                       .port = dg.senderPort,
                                       .hostName = extractPeerHostName(plaintext),
                                       .flowChannel = extractDiscoveryFlowChannel(payload),
                                       .packetClass = klass,
                                       .keyId = bytesToHex(frame.keyId),
                                       .packetSize = int(dg.data.size())};
            std::string id = peer.address + "|" + peer.hostName + "|" + peer.packetClass;
            if (seen.insert(id).second)
                peers.push_back(peer);
        }
    }
    return peers;
}

}  // namespace logi::flow::cli
