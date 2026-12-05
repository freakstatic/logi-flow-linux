#pragma once

#include "logi/flow/cli/CliCommandOptions.hpp"
#include "logi/flow/cli/CliTypes.hpp"
#include "logi/flow/cli/DaemonSettings.hpp"
#include "logi/flow/cli/HidSwitch.hpp"

#include <functional>
#include <istream>
#include <optional>
#include <ostream>
#include <string>
#include <vector>

namespace logi::flow::cli {

int commandSetup(const Args& args, std::ostream& out, std::ostream& err, bool* startDaemon = nullptr);

struct SetupRuntime {
    std::string settingsPath;
    DaemonSettings settings;
    std::vector<HidRawDeviceInfo> devices;
    bool interactive{false};
    std::function<std::optional<std::uint32_t>(const std::string&, int, std::ostream*, std::string*)> inferFlowChannel;
    std::function<bool(const std::string&, const DaemonSettings&)> saveSettings;
    std::function<void(std::ostream&)> reportInputDevicePermissions;
};

int runSetup(const SetupOptions& options, SetupRuntime& runtime, std::istream& in, std::ostream& out, std::ostream& err,
             bool* startDaemon = nullptr);

}
