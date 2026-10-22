#pragma once

#include "logi/flow/cli/ClipboardSession.hpp"

namespace logi::flow::cli {

// Pairing/advertised local data survives reconnect, outstanding remote requests
// and prepared frames encrypted with a previous session's keys do not.
class ClipboardSessionScope {
public:
    explicit ClipboardSessionScope(ClipboardSyncState& state) : state_(state) { resetClipboardSession(state_); }
    ~ClipboardSessionScope() { resetClipboardSession(state_); }
    ClipboardSessionScope(const ClipboardSessionScope&) = delete;
    ClipboardSessionScope& operator=(const ClipboardSessionScope&) = delete;
private:
    ClipboardSyncState& state_;
};

} // namespace logi::flow::cli
