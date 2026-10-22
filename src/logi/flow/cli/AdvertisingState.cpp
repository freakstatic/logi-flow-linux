
#include "logi/flow/cli/AdvertisingState.hpp"

#include "logi/flow/cli/CliCommon.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>

namespace logi::flow::cli {

AdvertisingState AdvertisingState::makeInitial(bool manualAdvertise, const std::string& removeGuardFile) {
    AdvertisingState s;
    s.untilMs = manualAdvertise ? 0 : kForever;
    std::error_code ec;
    s.pairAfterRemoveDiscoveryOnlyUntilMs =
        !removeGuardFile.empty() && std::filesystem::exists(removeGuardFile, ec) ? kForever : 0;
    return s;
}

bool AdvertisingState::removePendingGuardActive(logi::flow::cli::Clock::time_point daemonStart,
                                                const std::string& removeGuardFile) const {
    if (logi::flow::cli::elapsedMs(daemonStart) < pairAfterRemoveDiscoveryOnlyUntilMs)
        return true;
    if (removeGuardFile.empty())
        return false;
    std::error_code ec;
    return std::filesystem::exists(removeGuardFile, ec) && !ec;
}

bool AdvertisingState::advertisingActive(logi::flow::cli::Clock::time_point daemonStart) const {
    return untilMs == kForever || logi::flow::cli::elapsedMs(daemonStart) < untilMs;
}

bool AdvertisingState::pairingAdvertiseActive(logi::flow::cli::Clock::time_point daemonStart) const {
    return pairAdvertise && advertisingActive(daemonStart);
}

std::int64_t AdvertisingState::advertiseRemainingMs(logi::flow::cli::Clock::time_point daemonStart) const {
    if (untilMs == kForever)
        return -1;
    return std::max<std::int64_t>(0, untilMs - logi::flow::cli::elapsedMs(daemonStart));
}

bool AdvertisingState::startRemovePendingGuard(std::int64_t untilMs, const std::string& removeGuardFile,
                                               std::ostream& err) {
    pairAfterRemoveDiscoveryOnlyUntilMs = untilMs;
    loggedPairAfterRemoveWait = false;

    if (removeGuardFile.empty())
        return true;

    const std::filesystem::path guardPath(removeGuardFile);
    if (const auto parent = guardPath.parent_path(); !parent.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            err << "failed to create remove-from-flow guard directory " << parent << ": " << ec.message() << "\n";
            return false;
        }
    }

    std::ofstream guard(removeGuardFile, std::ios::trunc);
    if (!guard) {
        err << "failed to create remove-from-flow guard " << removeGuardFile << "\n";
        return false;
    }
    return true;
}

bool AdvertisingState::clearRemovePendingGuard(const char* reason, logi::flow::cli::Clock::time_point daemonStart,
                                               const std::string& removeGuardFile, std::ostream& out) {
    std::error_code ec;
    const bool fileGuarded = !removeGuardFile.empty() && std::filesystem::exists(removeGuardFile, ec);
    const bool wasGuarded =
        logi::flow::cli::elapsedMs(daemonStart) < pairAfterRemoveDiscoveryOnlyUntilMs || fileGuarded;
    pairAfterRemoveDiscoveryOnlyUntilMs = 0;
    loggedPairAfterRemoveWait = false;
    if (fileGuarded) {
        std::filesystem::remove(removeGuardFile, ec);
        if (ec)
            out << "failed to remove remove-from-flow guard " << removeGuardFile << ": " << ec.message() << "\n";
    }
    if (wasGuarded)
        out << "cleared remove-from-flow pending guard for " << reason << "\n";
    return wasGuarded;
}

}  // namespace logi::flow::cli
