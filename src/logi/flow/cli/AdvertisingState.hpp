#pragma once

#include "logi/flow/cli/CliTypes.hpp"

#include <cstdint>
#include <iostream>
#include <limits>
#include <set>
#include <string>

namespace logi::flow::cli {

inline constexpr std::int64_t kPairAfterRemoveTimeoutMs = 30000;

struct AdvertisingState {
    static constexpr std::int64_t kForever = std::numeric_limits<std::int64_t>::max();

    std::int64_t untilMs = 0;

    bool pairAdvertise = false;

    bool pairOutboundAttempted = false;

    bool pairAdvertiseAfterRemove = false;

    std::int64_t pairAfterRemoveDiscoveryOnlyUntilMs = 0;

    std::int64_t pairAdvertiseDiscoveryOnlyUntilMs = 0;

    bool loggedPairAfterRemoveWait = false;

    std::set<std::string> pingedBeaconSources;

    static AdvertisingState makeInitial(bool manualAdvertise, const std::string& removeGuardFile);

    [[nodiscard]] bool removePendingGuardActive(logi::flow::cli::Clock::time_point daemonStart,
                                                const std::string& removeGuardFile) const;

    [[nodiscard]] bool advertisingActive(logi::flow::cli::Clock::time_point daemonStart) const;

    [[nodiscard]] bool pairingAdvertiseActive(logi::flow::cli::Clock::time_point daemonStart) const;

    [[nodiscard]] std::int64_t advertiseRemainingMs(logi::flow::cli::Clock::time_point daemonStart) const;

    bool startRemovePendingGuard(std::int64_t untilMs, const std::string& removeGuardFile, std::ostream& err);

    bool clearRemovePendingGuard(const char* reason, logi::flow::cli::Clock::time_point daemonStart,
                                 const std::string& removeGuardFile, std::ostream& out);
};

}
