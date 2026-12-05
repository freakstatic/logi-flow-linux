#include "logi/flow/cli/CliPeers.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/CliOptionParser.hpp"
#include "logi/flow/cli/CliServeConfig.hpp"
#include "logi/flow/cli/CliUsage.hpp"
#include "logi/flow/cli/SocketUtil.hpp"
#include "logi/flow/lib/protocol/ProtocolContext.hpp"

#include <set>

namespace logi::flow::cli {

using logi::flow::lib::DiscoveryKind;
using logi::flow::lib::parseDiscoveryDatagram;
using logi::flow::lib::ProtocolContext;

constexpr std::uint16_t kDiscoveryPort{kFlowDiscoveryPort};

std::vector<Peer> scanPeers(const std::string& bindAddress, const std::string& broadcastAddress, int timeoutMs,
                            bool active, std::ostream& err) {
    std::vector<Peer> peers;
    std::set<std::string> seen;
    const Bytes bootstrapKey = hexToBytes(kBootstrapKeyHex);
    const Bytes bootstrapKeyId = hexToBytes(kBootstrapKeyIdHex);
    UniqueFd fd(createUdpBind(bindAddress, kDiscoveryPort, err, "discovery"));
    if (!fd)
        return peers;
    if (active) {
        const auto codec = ProtocolContext::create({lib::defaultDeviceIdentity(), {}});
        const auto frame =
            codec ? codec.value().discoveryFrame(DiscoveryKind::Initiate, {}, 1, bootstrapKeyId, bootstrapKey)
                  : core::Result<Bytes>(codec.error());
        if (!frame) {
            err << "failed to build discovery packet: " << frame.error().message() << "\n";
        } else {
            for (int i = 0; i < 3; ++i)
                static_cast<void>(writeUdpDatagram(frame.value(), broadcastAddress, kDiscoveryPort));
        }
    }
    const auto start = Clock::now();
    while (elapsedMs(start) < timeoutMs) {
        int remaining = std::max(50, timeoutMs - static_cast<int>(elapsedMs(start)));
        if (!fdReadable(fd.get(), std::min(remaining, 250)))
            continue;
        UdpDatagram datagram;
        while (recvUdpDatagram(fd.get(), &datagram)) {
            const auto observation = parseDiscoveryDatagram(datagram.data, bootstrapKeyId, bootstrapKey);
            if (!observation)
                continue;
            Peer peer{datagram.senderAddress,
                      datagram.senderPort,
                      observation->hostName,
                      observation->flowChannel,
                      observation->packetClass,
                      bytesToHex(observation->keyId),
                      static_cast<int>(datagram.data.size())};
            std::string id = peer.address + "|" + peer.hostName + "|" + peer.packetClass;
            if (!seen.insert(id).second)
                continue;
            peers.push_back(std::move(peer));
        }
    }
    return peers;
}

void printPeers(const std::vector<Peer>& peers, bool asJson, bool debug, std::ostream& out) {
    if (asJson) {
        out << "[\n";
        for (std::size_t i = 0; i < peers.size(); ++i) {
            const auto& p = peers[i];
            out << "  {\"address\":" << jq(p.address) << ",\"port\":" << p.port << ",\"hostName\":" << jq(p.hostName)
                << ",\"flowChannel\":" << (p.flowChannel ? std::to_string(*p.flowChannel) : "null")
                << ",\"packetClass\":" << jq(p.packetClass) << ",\"keyId\":" << jq(p.keyId)
                << ",\"packetSize\":" << p.packetSize << "}" << (i + 1 == peers.size() ? "" : ",") << "\n";
        }
        out << "]\n";
        return;
    }
    for (const auto& p : peers) {
        out << p.address << ":" << p.port << " host=" << (p.hostName.empty() ? "?" : p.hostName);
        if (p.flowChannel)
            out << " flowChannel=" << *p.flowChannel;
        if (debug)
            out << " class=" << p.packetClass << " keyId=" << p.keyId.substr(0, 8) << " size=" << p.packetSize;
        out << "\n";
    }
}

std::string peersControlReply(const std::vector<Peer>& peers, bool debug) {
    std::ostringstream reply;
    reply << "ok peers=" << peers.size() << "\n";

    for (const Peer& peer : peers) {
        reply << peer.address << ":" << peer.port << " host=" << (peer.hostName.empty() ? "?" : peer.hostName);
        if (peer.flowChannel)
            reply << " flowChannel=" << *peer.flowChannel;
        if (debug) {
            reply << " class=" << peer.packetClass << " keyId=" << peer.keyId.substr(0, 8)
                  << " size=" << peer.packetSize;
        }
        reply << "\n";
    }

    return reply.str();
}

int commandScan(const Args& args, std::ostream& out, std::ostream& err) {
    if (hasArg(args, "--help") || hasArg(args, "-h")) {
        static_cast<void>(usageForTopic("scan", out));
        return 0;
    }
    std::string optionError;
    if (!parseCliOptions(args,
                         {{"--bind", true},
                          {"--broadcast", true},
                          {"--timeout-ms", true},
                          {"--passive", false},
                          {"--json", false},
                          {"--debug", false}},
                         false, "scan", &optionError)) {
        err << optionError << "\n";
        return 2;
    }
    std::string bindAddress = argValue(args, "--bind");
    if (bindAddress.empty())
        bindAddress = "0.0.0.0";
    std::string broadcastAddress = argValue(args, "--broadcast");
    if (broadcastAddress.empty())
        broadcastAddress = defaultIpv4BroadcastAddress(bindAddress);
    if (!validIpOrAny(bindAddress) || !validIpOrAny(broadcastAddress)) {
        err << "invalid --bind or --broadcast address\n";
        return 2;
    }
    int timeoutMs = 3000;
    const auto timeoutValue = argValue(args, "--timeout-ms");
    if (!timeoutValue.empty()) {
        auto v = parseInt(timeoutValue);
        if (!v || *v <= 0) {
            err << "invalid --timeout-ms\n";
            return 2;
        }
        timeoutMs = *v;
    }
    auto peers = scanPeers(bindAddress, broadcastAddress, timeoutMs, !hasArg(args, "--passive"), err);
    printPeers(peers, hasArg(args, "--json"), hasArg(args, "--debug"), out);
    err << "peers found: " << peers.size() << "\n";
    return peers.empty() ? 1 : 0;
}

}
