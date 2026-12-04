#pragma once

namespace logi::flow::ui {

// One automatic attempt per UI run. Status polling, Flow reconnects and lost
// permissions never reset this latch. Manual actions consume it too.
class ClipboardStartupPolicy {
public:
    bool takeRequest(bool eligible, bool pointerApprovalPending) {
        if (_attempted || !eligible || pointerApprovalPending)
            return false;
        _attempted = true;  // Set before starting an asynchronous request.
        return true;
    }
    void manualAction() { _attempted = true; }
    bool attempted() const { return _attempted; }

private:
    bool _attempted = false;
};

}  // namespace logi::flow::ui
