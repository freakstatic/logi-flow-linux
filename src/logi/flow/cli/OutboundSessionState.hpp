#pragma once

namespace logi::flow::cli {

// Daemon-level outbound activity and the completed attempt's result. Keys,
// readiness, counters and queued switches belong exclusively to FlowSession.
struct OutboundSessionState {
    bool active = false;
    bool lastHandoffCompleted = false;
    bool lastPaired = false;
    // One fresh attempt timed out before any Settings, with a successfully
    // persisted provisional endpoint. Never a confirmation/operational result.
    bool lastProvisionalContinuation = false;

    void clear() { active = false; }
};

}  // namespace logi::flow::cli
