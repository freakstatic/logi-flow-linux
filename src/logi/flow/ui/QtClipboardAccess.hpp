#pragma once

#include "logi/flow/ui/ClipboardController.hpp"

namespace logi::flow::ui {

// Desktop adapter only. The transfer controller and its tests use ClipboardAccess
// without depending on QClipboard, window widgets, or a live display server.
[[nodiscard]] ClipboardAccess qtClipboardAccess();

}  // namespace logi::flow::ui
