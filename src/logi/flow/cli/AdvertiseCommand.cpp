#include "logi/flow/cli/AdvertiseCommand.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/SocketUtil.hpp"

#include <algorithm>

namespace logi::flow::cli {

std::optional<AdvertiseRequest> parseAdvertiseRequest(const Args& tokens, Bytes* error) {
    if (error)
        error->clear();
    AdvertiseRequest request;
    request.peerAddress = tokenValue(tokens, "peer");
    request.forcePair = std::ranges::find(tokens, "pair") != tokens.end();
    request.postRemove = std::ranges::find(tokens, "after-remove") != tokens.end() ||
                         std::ranges::find(tokens, "post-remove") != tokens.end();
    if (std::ranges::find(tokens, "stop") != tokens.end()) {
        request.mode = AdvertiseMode::Stop;
        return request;
    }
    const auto secondsValue = tokenValue(tokens, "seconds");
    const auto msValue = tokenValue(tokens, "ms");
    bool valueOk = true;
    if (!msValue.empty()) {
        const auto value = parseInt(msValue);
        valueOk = value.has_value();
        if (value)
            request.durationMs = *value;
    } else if (!secondsValue.empty()) {
        const auto value = parseDouble(secondsValue);
        valueOk = value && *value > 0.0 && *value <= 600.0;
        if (valueOk)
            request.durationMs = static_cast<int>(*value * 1000.0);
    }
    const auto fail = [&](const char* reply) -> std::optional<AdvertiseRequest> {
        if (error)
            *error = reply;
        return std::nullopt;
    };
    if (!request.peerAddress.empty() && !validIpOrAny(request.peerAddress))
        return fail("error invalid advertise peer address\n");
    if (!valueOk || request.durationMs <= 0 || request.durationMs > 600000)
        return fail("error invalid advertise duration; use seconds/ms up to 600s\n");
    return request;
}

}
