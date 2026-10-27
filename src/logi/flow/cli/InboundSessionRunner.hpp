#pragma once

#include "logi/flow/cli/SessionRuntime.hpp"

namespace logi::flow::cli {

struct InboundSessionResult {
    int frames = 0;
    bool connected = false;
    bool unpairRequested = false;
};

[[nodiscard]] InboundSessionResult runInboundSession(SessionRuntimeContext& context, int socket,
                                                     const std::string& peerAddress, Clock::time_point loopStart,
                                                     std::int64_t timeoutMs);

}  // namespace logi::flow::cli
