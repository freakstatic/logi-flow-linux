#pragma once

#include "logi/flow/cli/ClipboardTaskWorker.hpp"
#include "logi/flow/session/ClipboardState.hpp"

#include <memory>

namespace logi::flow::cli {

struct ClipboardSyncState : session::ClipboardState {
    std::shared_ptr<ClipboardTaskWorker> fileWorker;
};

}  // namespace logi::flow::cli
