#pragma once

#include "logi/flow/cli/CliTypes.hpp"

#include <functional>
#include <iosfwd>

namespace logi::flow::cli {

struct DeviceCommandResult {
    Bytes reply;
    bool refreshSessions = false;
};

DeviceCommandResult handleDeviceSettingsCommand(const Args& args,
                                                const std::function<Bytes()>& reloadRuntimeDeviceSettings,
                                                std::ostream& log, std::ostream& err);

int commandDevice(const Args& args, std::ostream& out, std::ostream& err);

}  // namespace logi::flow::cli
