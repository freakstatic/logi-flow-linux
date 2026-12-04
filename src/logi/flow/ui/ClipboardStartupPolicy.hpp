#pragma once

namespace logi::flow::ui {

class ClipboardStartupPolicy {
public:
    bool takeRequest(bool eligible, bool pointerApprovalPending) {
        if (_attempted || !eligible || pointerApprovalPending)
            return false;
        _attempted = true;
        return true;
    }
    void manualAction() { _attempted = true; }
    bool attempted() const { return _attempted; }

private:
    bool _attempted = false;
};

}
