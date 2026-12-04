#pragma once

#include "logi/flow/cli/CliClipboardAdapter.hpp"

namespace logi::flow::cli {

// Pairing/advertised local data survives reconnect, outstanding remote requests
// and prepared frames encrypted with a previous session's keys do not.
class ClipboardSessionScope {
public:
    explicit ClipboardSessionScope(ClipboardSyncState& state) : _state(state) { resetClipboardSession(_state); }
    ~ClipboardSessionScope() { resetClipboardSession(_state); }
    ClipboardSessionScope(const ClipboardSessionScope&) = delete;
    ClipboardSessionScope& operator=(const ClipboardSessionScope&) = delete;

private:
    ClipboardSyncState& _state;
};

}  // namespace logi::flow::cli
