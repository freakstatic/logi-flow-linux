#pragma once

#include "logi/flow/cli/ControlDispatcher.hpp"
#include "logi/flow/cli/ControlInput.hpp"

namespace logi::flow::cli {

// Idle-daemon control only. Active sessions use SessionControlHandler directly;
// there is no temporary protocol pointer/callback binding into a long-lived handler.
struct PreSessionControlHandler {
    int controlFd;
    const bool& controlEnabled;
    ControlDispatcher& dispatcher;
    ControlInput& controlInput;

    void process();
};

}  // namespace logi::flow::cli
