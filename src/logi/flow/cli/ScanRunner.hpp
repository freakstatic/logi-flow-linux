#pragma once

#include "logi/flow/cli/AdvertisingState.hpp"
#include "logi/flow/cli/CliPeers.hpp"
#include "logi/flow/cli/CliTypes.hpp"
#include "logi/flow/cli/ControlReply.hpp"
#include "logi/flow/cli/SocketUtil.hpp"
#include "logi/flow/lib/protocol/FlowProtocol.hpp"
#include "logi/flow/lib/protocol/ProtocolContext.hpp"

#include <memory>
#include <set>
#include <string>
#include <vector>

namespace logi::flow::cli {

struct ScanRunner {
    const Bytes& bootstrapKeyId;
    const Bytes& bootstrapKey;
    std::string& error;
    const std::set<std::string>& localIps;
    AdvertisingState& adState;
    const logi::flow::cli::Clock::time_point& daemonStart;

    const std::uint32_t& localChannel;

    const std::string& broadcastAddress;
    const std::string& peerAddress;
    lib::ProtocolIdentity protocolIdentity{lib::defaultDeviceIdentity(), {}};

    PendingControlReply begin(int scanMs, bool active, bool debug, Clock::time_point now = Clock::now());
    void observe(const UdpDatagram& datagram, std::uint16_t port, const lib::DiscoveryObservation& observation,
                 Clock::time_point now = Clock::now());

    struct Scan {
        Clock::time_point deadline;
        std::set<std::string> seen;
        std::vector<Peer> peers;
    };

    std::vector<std::weak_ptr<Scan>> scans;
};

}
