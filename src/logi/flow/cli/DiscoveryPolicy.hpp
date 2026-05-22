
#pragma once

#include "logi/flow/cli/AdvertisingState.hpp"
#include "logi/flow/cli/CliTypes.hpp"
#include "logi/flow/cli/PeerMatcher.hpp"
#include "logi/flow/cli/PeerState.hpp"

#include <cstdint>
#include <functional>
#include <iosfwd>
#include <optional>
#include <string>

namespace logi::flow::cli {

// Saved-peer/discovery response policy for the daemon.
//
// DiscoveryProcessor owns packet parsing and UDP responses; this helper owns
// the policy questions it asks while draining packets:
//   * does a newly discovered address update the persisted peer?
//   * should we answer InitiateDiscovery from this source?
//   * should we answer Beacon from this source?
//
// Keeping the policy here leaves packet parsing in DiscoveryProcessor
// and long-lived daemon state at the command boundary.
struct DiscoveryPolicy {
    PeerMatcher& matcher;
    AdvertisingState& adState;
    logi::flow::cli::PersistedPeerState& peerState;

    const std::string& peerAddress;
    const std::string& advertisePeerAddress;
    const bool& postRemovePairingSessionActive;
    const logi::flow::cli::Clock::time_point& daemonStart;

    std::ostream& out;
    std::function<bool(const logi::flow::cli::PersistedPeerState&)> saveKnownPeerState;

    bool refreshPeerAddressFromDiscovery(const std::string& address, const std::optional<std::uint32_t>& channel,
                                         const std::string& hostName, const char* source);

    [[nodiscard]] bool explicitAdvertisePeerMatches(const std::string& address) const;

    [[nodiscard]] bool shouldAnswerInitiateDiscovery(const std::string& address,
                                                     const std::optional<std::uint32_t>& channel = std::nullopt,
                                                     const std::string& hostName = std::string{}) const;

    [[nodiscard]] bool shouldAnswerBeacon(const std::string& address,
                                          const std::optional<std::uint32_t>& channel = std::nullopt,
                                          const std::string& hostName = std::string{}) const;
};

}  // namespace logi::flow::cli
