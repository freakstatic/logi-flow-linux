#pragma once

#include "logi/flow/cli/CliCommon.hpp"

namespace logi::flow::cli {

struct HidSwitchPolicy {
    bool enabled = true;
    bool dryRun = false;
    std::optional<int> index{};
    std::optional<int> timeoutMs{};
    friend bool operator==(const HidSwitchPolicy&, const HidSwitchPolicy&) = default;
};

inline std::optional<HidSwitchPolicy> parseHidSwitchPolicy(const Args& tokens, std::string* error) {
    HidSwitchPolicy policy;
    policy.enabled = !hasArg(tokens, "no-hid") && !hasArg(tokens, "flow-only");
    policy.dryRun = hasArg(tokens, "hid-dry-run");
    const auto index = tokenValue(tokens, "hid-index");
    const auto timeout = tokenValue(tokens, "hid-timeout-ms");
    if (!index.empty()) {
        policy.index = parseInt(index);
        if (!policy.index || *policy.index < 0) {
            if (error)
                *error = "invalid hid-index";
            return std::nullopt;
        }
    }
    if (!timeout.empty()) {
        policy.timeoutMs = parseInt(timeout);
        if (!policy.timeoutMs || *policy.timeoutMs <= 0 || *policy.timeoutMs > 60000) {
            if (error)
                *error = "invalid hid-timeout-ms; use 1..60000";
            return std::nullopt;
        }
    }
    return policy;
}

}  // namespace logi::flow::cli
