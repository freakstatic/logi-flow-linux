// SPDX-License-Identifier: GPL-2.0-or-later

#include "logi/flow/cli/DiscoveryPolicy.hpp"
#include "logi/flow/cli/DiscoveryProcessor.hpp"
#include "logi/flow/lib/protocol/FlowProtocol.hpp"

#include "TestSupport.hpp"

#include <sstream>

namespace {

using namespace logi::flow::cli;
using logi::test::require;

void testDiscoveryPolicyPeerMatchingAndAdvertising() {
    PersistedPeerState peer;
    peer.valid = true;
    peer.confirmed = true;
    peer.peerAddress = "192.0.2.10";
    peer.peerHostName = "WIN-PEER";
    peer.peerChannel = 1;

    PeerConnectionState connection;
    connection.reconnectEnabled = true;
    connection.savedPeerPresenceEnabled = true;
    connection.savedPeerReconnectEnabled = true;
    PeerMatcher matcher{peer, connection};
    AdvertisingState adState;
    const auto start = Clock::now();
    std::string fixedPeer;
    std::ostringstream out;
    int saveCalls = 0;

    DiscoveryPolicy policy{
        .matcher = matcher,
        .adState = adState,
        .peerState = peer,
        .peerAddress = fixedPeer,
        .connection = connection,
        .daemonStart = start,
        .out = out,
        .saveKnownPeerState =
            [&](const PersistedPeerState& updated) {
                ++saveCalls;
                peer = updated;
                return true;
            },
    };

    // Saved peer InitiateDiscovery is answered even when advertising is idle;
    // passive Beacon replies require an active advertise window.
    require(policy.shouldAnswerInitiateDiscovery("192.0.2.10", 1, "WIN-PEER"), "saved peer InitiateDiscovery rejected");
    require(!policy.shouldAnswerBeacon("192.0.2.10", 1, "WIN-PEER"), "passive beacon answered while advertising idle");

    // Unknown peer rejected when not advertising.
    require(!policy.shouldAnswerInitiateDiscovery("192.0.2.99", 2, "OTHER"),
            "unknown peer accepted while advertising idle");
    require(!policy.shouldAnswerBeacon("192.0.2.99", 2, "OTHER"), "unknown beacon accepted while advertising idle");

    // Opening a targeted advertise window allows only the matching address.
    adState.untilMs = 60000;
    adState.pairAdvertise = true;
    fixedPeer = "192.0.2.99";
    require(policy.explicitAdvertisePeerMatches("192.0.2.99"), "explicit advertise target did not match");
    require(!policy.explicitAdvertisePeerMatches("192.0.2.100"), "non-matching explicit advertise target matched");
    require(policy.shouldAnswerInitiateDiscovery("192.0.2.99", 2, "OTHER"),
            "explicitly advertised target InitiateDiscovery rejected");
    require(policy.shouldAnswerBeacon("192.0.2.99", 2, "OTHER"), "explicitly advertised target Beacon rejected");
    require(!policy.shouldAnswerInitiateDiscovery("192.0.2.100", 2, "OTHER"),
            "untargeted peer accepted during targeted advertise");
    require(!policy.shouldAnswerBeacon("192.0.2.100", 2, "OTHER"),
            "untargeted beacon accepted during targeted advertise");

    // Refreshing peer address updates persisted address when host + channel match.
    fixedPeer.clear();
    require(policy.refreshPeerAddressFromDiscovery("192.0.2.20", 1, "WIN-PEER", "test-beacon"),
            "peer address migration failed");
    require(peer.peerAddress == "192.0.2.20" && saveCalls == 1, "migrated peer address was not persisted");
}

void testDiscoveryProcessorDrainOnUnopenedFdsIsNoOp() {
    namespace wire = logi::flow::lib;
    const Bytes bootstrapId = wire::hexToBytes(std::string(wire::kBootstrapKeyIdHex));
    const Bytes bootstrapKey = wire::hexToBytes(std::string(wire::kBootstrapKeyHex));
    const std::set<std::string> localIps{"127.0.0.1"};
    PersistedPeerState peer;
    AdvertisingState adState;
    PeerConnectionState connection;
    PeerMatcher matcher{peer, connection};
    std::string udpError;
    UdpSender udp{0, bootstrapId, bootstrapKey, udpError, "linux-test", "127.0.0.1"};
    const auto start = Clock::now();
    const bool outboundSessionActive = false;
    std::string fixedPeer;
    std::string removeGuardFile;
    std::ostringstream out;
    OutboundQueue outQueue{
        .adState = adState,
        .matcher = matcher,
        .peerState = peer,
        .outboundSessionActive = outboundSessionActive,
        .peerAddress = fixedPeer,
        .removeGuardFile = removeGuardFile,
        .connection = connection,
        .out = out,
        .daemonStart = start,
    };

    DiscoveryProcessor processor{
        .udpFd = -1,
        .udpPeerFd = -1,
        .bootstrapKeyId = bootstrapId,
        .bootstrapKey = bootstrapKey,
        .localIps = localIps,
        .adState = adState,
        .matcher = matcher,
        .peerState = peer,
        .udp = udp,
        .outQueue = outQueue,
        .daemonStart = start,
        .connection = connection,
        .peerAddress = fixedPeer,
        .out = out,
        .saveKnownPeerState = [](const PersistedPeerState&) { return true; },
        .refreshPeerAddressFromDiscovery = [](const std::string&, const std::optional<std::uint32_t>&,
                                              const std::string&, const char*) { return false; },
        .shouldAnswerInitiateDiscovery = [](const std::string&, const std::optional<std::uint32_t>&,
                                            const std::string&) { return false; },
        .shouldAnswerBeacon = [](const std::string&, const std::optional<std::uint32_t>&,
                                 const std::string&) { return false; },
    };

    // Must return cleanly without touching sockets when both FDs are -1.
    processor.drain();
    require(out.str().empty(), "unopened discovery processor emitted unexpected output");
}

}  // namespace

int main() {
    return logi::test::runTestSuite("DiscoveryProcessorTest", [] {
        testDiscoveryPolicyPeerMatchingAndAdvertising();
        testDiscoveryProcessorDrainOnUnopenedFdsIsNoOp();
    });
}
