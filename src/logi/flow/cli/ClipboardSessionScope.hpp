#pragma once

#include "logi/flow/cli/CliClipboardAdapter.hpp"

namespace logi::flow::cli {

class ClipboardSessionScope {
public:
    explicit ClipboardSessionScope(ClipboardSyncState& state) : _state(state) { resetClipboardSession(_state); }
    ~ClipboardSessionScope() { resetClipboardSession(_state); }
    ClipboardSessionScope(const ClipboardSessionScope&) = delete;
    ClipboardSessionScope& operator=(const ClipboardSessionScope&) = delete;

private:
    ClipboardSyncState& _state;
};

}
