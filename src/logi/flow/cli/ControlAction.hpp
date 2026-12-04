#pragma once

#include "logi/flow/cli/ControlReply.hpp"

namespace logi::flow::cli {

enum class ControlAction {
    AdvertiseClipboardText,
    AdvertiseClipboardFiles
};

using ControlDispatchResult = std::variant<Bytes, PendingControlReply, ControlAction>;

}
