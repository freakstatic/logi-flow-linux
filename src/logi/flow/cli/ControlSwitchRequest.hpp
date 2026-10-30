#pragma once

#include "logi/flow/cli/HidSwitchPolicy.hpp"

namespace logi::flow::cli {

struct ControlSwitchRequest {
    std::uint32_t direction = 0;
    double position = 0.55;
    int count = 1;
    bool adaptiveRetry = true;
    HidSwitchPolicy hid;
};

// The same grammar and defaults apply to inbound and outbound control paths.
inline std::optional<ControlSwitchRequest> parseControlSwitchRequest(const Args& tokens, std::string* error) {
    ControlSwitchRequest request;
    const auto direction = tokenValue(tokens, "direction");
    const auto position = tokenValue(tokens, "pos");
    const auto count = tokenValue(tokens, "count");
    const auto fail = [&](const char* message) -> std::optional<ControlSwitchRequest> {
        if (error)
            *error = message;
        return std::nullopt;
    };
    if (direction.empty() || !parseDirectionValue(direction, &request.direction))
        return fail("invalid direction; use 0|1|forward|reverse|left|right");
    const auto parsedPosition = position.empty() ? std::optional<double>(0.55) : parseDouble(position);
    if (!parsedPosition || *parsedPosition < 0 || *parsedPosition > 1)
        return fail("invalid pos; use 0.0..1.0");
    const auto parsedCount = count.empty() ? std::optional<int>(1) : parseInt(count);
    if (!parsedCount || *parsedCount <= 0 || *parsedCount > 10)
        return fail("invalid count; use 1..10");
    const auto policy = parseHidSwitchPolicy(tokens, error);
    if (!policy)
        return std::nullopt;
    request.position = *parsedPosition;
    request.count = *parsedCount;
    request.adaptiveRetry = count.empty();
    request.hid = *policy;
    return request;
}

}  // namespace logi::flow::cli
