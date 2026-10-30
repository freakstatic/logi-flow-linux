#pragma once

#include "logi/flow/cli/CliTypes.hpp"

#include <functional>
#include <optional>
#include <variant>

namespace logi::flow::cli {

struct PendingControlReply {
    Clock::time_point expiresAt;
    // Called once per event-loop turn; must never wait or perform blocking I/O.
    std::function<std::optional<Bytes>(Clock::time_point)> poll;
};

using ControlReply = std::variant<Bytes, PendingControlReply>;

}  // namespace logi::flow::cli
