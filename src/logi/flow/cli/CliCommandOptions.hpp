#pragma once

#include "logi/flow/cli/CliTypes.hpp"

#include <cstdint>
#include <optional>
#include <string>

namespace logi::flow::cli {

struct SetupOptions {
    std::optional<std::string> mouseIndex;
    std::optional<std::string> keyboardIndex;
    std::optional<std::uint32_t> channel;
    bool help{false};
    bool dryRun{false};
    bool start{false};
    bool disableLinkDevice{false};
};

struct StatusOptions {
    std::string host{"127.0.0.1"};
    int port{59900};
    int intervalMs{1000};
    bool help{false};
    bool watch{false};
    bool raw{false};
    bool json{false};
};

[[nodiscard]] bool parseSetupOptions(const Args& args, SetupOptions* options, std::string* error);
[[nodiscard]] bool parseStatusOptions(const Args& args, StatusOptions* options, std::string* error);
[[nodiscard]] std::optional<bool> parseLinkDeviceChoice(const std::string& response, bool defaultEnabled);

}
