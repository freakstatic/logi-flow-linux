#pragma once

#include "logi/flow/cli/CliTypes.hpp"

#include <optional>
#include <string>

namespace logi::flow::cli {

enum class AdvertiseMode {
    Start,
    Stop
};

struct AdvertiseRequest {
    AdvertiseMode mode = AdvertiseMode::Start;
    int durationMs = 30000;
    std::string peerAddress{};
    bool forcePair = false;
    bool postRemove = false;
};

[[nodiscard]] std::optional<AdvertiseRequest> parseAdvertiseRequest(const Args& tokens, Bytes* error);

}
