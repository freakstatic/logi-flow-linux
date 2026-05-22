
#include "logi/flow/cli/ChannelScan.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/CliServeConfig.hpp"  // kFlowDiscoveryPort, kFlowPeerDiscoveryPort
#include "logi/flow/cli/SocketUtil.hpp"      // recvUdpDatagram, UdpDatagram, etc.

#include <chrono>
#include <thread>

namespace logi::flow::cli {

using logi::flow::lib::decryptAesGcm;
using logi::flow::lib::extractDiscoveryFlowChannel;
using logi::flow::lib::nextFlowChannel;
using logi::flow::lib::parseFarsPacket;
using logi::flow::lib::parseMarconiFrame;
using logi::flow::lib::plaintextPacketOffset;

namespace {

constexpr int kStartupScanMs = 10000;
constexpr int kScanLoopSleepMs = 50;
constexpr std::uint32_t kFallbackChannel = 2;

// Cycle a channel value through 0..3.  Duplicated here so the scan
// stays self-contained and doesn't depend on the order in which the
// matching helper in FlowProtocol is exported.
std::uint32_t nextChannelCycling(std::uint32_t ch) {
    return ch > 3 ? ch - 3 : ch + 1;
}

// Walk at most `maxSteps` forward from `start` (with wrap-around 0..3)
// and return the first slot not in `occupied`.  Returns `start` if
// every slot in the window is occupied.
std::uint32_t pickFirstFree(const std::set<std::uint32_t>& occupied, std::uint32_t start, int maxSteps) {
    if (!occupied.count(start))
        return start;
    for (int i = 1; i <= maxSteps; ++i) {
        const std::uint32_t candidate = nextChannelCycling(start + i - 1);
        if (!occupied.count(candidate))
            return candidate;
    }
    return start;
}

}  // namespace

ChannelScanResult scanForFreeChannel(int udpFd, int udpPeerFd, const Bytes& bootstrapKey, int scanMs,
                                     std::ostream& out) {
    ChannelScanResult result;

    if (scanMs <= 0)
        scanMs = kStartupScanMs;

    out << "auto-flow: scanning for " << (scanMs / 1000) << "s to detect occupied channels...\n";
    out.flush();

    // Phase 1: listen on the two UDP sockets for `scanMs`, recording
    // every flowChannel=N we see.
    const auto scanStart = Clock::now();
    while (elapsedMs(scanStart) < static_cast<std::int64_t>(scanMs)) {
        for (auto [fd, rxPort] :
             {std::pair<int, std::uint16_t>{udpFd, kFlowDiscoveryPort}, {udpPeerFd, kFlowPeerDiscoveryPort}}) {
            if (fd < 0)
                continue;
            UdpDatagram dg;
            while (recvUdpDatagram(fd, &dg)) {
                if (dg.senderAddress.empty())
                    continue;
                Frame frame;
                if (!parseMarconiFrame(dg.data, &frame, nullptr))
                    continue;
                Bytes pt;
                if (!decryptAesGcm(frame, bootstrapKey, &pt, nullptr))
                    continue;
                const auto off = plaintextPacketOffset(pt);
                const Bytes body = off.has_value() ? pt.substr(static_cast<std::size_t>(off.value())) : pt;
                std::string cls;
                Bytes pay;
                (void)parseFarsPacket(body, &cls, &pay);
                if (auto ch = extractDiscoveryFlowChannel(pay)) {
                    result.occupiedChannels.insert(*ch);
                    out << "  startup scan: " << dg.senderAddress << " flowChannel=" << *ch << " (" << cls << ")\n";
                }
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(kScanLoopSleepMs));
    }

    out << "auto-flow: occupied channels: ";
    for (auto c : result.occupiedChannels)
        out << c << " ";
    out.flush();

    // Phase 2: pick a free channel.  The original inline algorithm
    // did this in two passes:
    //   (a) Start at `nextFlowChannel(*occupied.begin())` and walk
    //       up to 3 slots forward, returning the first free one.
    //       That's our "first pick".
    //   (b) Fall back to channel 2 if the first pick somehow came
    //       back negative (impossible unless `occupied` is empty,
    //       which is handled separately by leaving `localChannel`
    //       alone).
    //   (c) Re-check: if the resolved channel is still in `occupied`
    //       (can happen if the first walk only saw one slot), bump
    //       up to 3 more times.  This is what kept things stable
    //       when we heard from a peer in the middle of a channel
    //       handoff.
    if (result.occupiedChannels.empty())
        return result;

    const std::uint32_t firstOccupied = *result.occupiedChannels.begin();
    std::uint32_t preferred = nextFlowChannel(firstOccupied);
    preferred = pickFirstFree(result.occupiedChannels, preferred, 3);
    result.localChannel = int(preferred);
    if (!result.localChannel.has_value())
        result.localChannel = int(kFallbackChannel);
    if (result.occupiedChannels.count(std::uint32_t(result.localChannel.value()))) {
        const int old = result.localChannel.value();
        for (int i = 0; i < 3; ++i) {
            const std::uint32_t candidate = nextChannelCycling(result.localChannel.value() + i - (i > 3 ? 3 : i));
            if (!result.occupiedChannels.count(candidate)) {
                result.localChannel = int(candidate);
                break;
            }
        }
        if (result.localChannel.value() == old)
            result.localChannel = int(nextChannelCycling(std::uint32_t(result.localChannel.value())));
    }

    return result;
}

}  // namespace logi::flow::cli
