#pragma once

namespace logi::flow::ui {

// One automatic attempt per UI run. Status polling, Flow reconnects and lost
// permissions never reset this latch. Manual actions consume it too.
class ClipboardStartupPolicy {
public:
    bool takeRequest(bool eligible, bool pointerApprovalPending) {
        if (m_attempted || !eligible || pointerApprovalPending)
            return false;
        m_attempted = true; // Set before starting an asynchronous request.
        return true;
    }
    void manualAction() { m_attempted = true; }
    bool attempted() const { return m_attempted; }

private:
    bool m_attempted = false;
};

} // namespace logi::flow::ui
