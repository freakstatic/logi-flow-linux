// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <optional>

namespace logi::flow::ui {

// Widget-free state machine governing automatic portal edge arming,
// return-edge guards, mouse-ownership recovery, and host-switch lockouts.
struct EdgeAutomationState {
    enum class RecoveryDisposition {
        NoPortalAction,
        PauseRequired,
        SuspendAndWait,
    };

    struct RecoveryCompletion {
        bool ownershipRecovered = false;
        bool returnCompleted = false;
    };

    bool blocked = false;
    bool away = false;
    bool returning = false;      // Until the no-switch guard completes AND local mouse ownership is confirmed.
    bool ownershipWait = false;  // Consent retained, but capture/switching blocked until recovery + guard.
    bool returnGuard = false;
    bool waitingForSwitchAck = false;
    bool flowEnableInFlight = false;

    [[nodiscard]] bool edgeDispatchBlocked(bool usePortal, bool multiPeer,
                                           std::optional<bool> localMouse) const noexcept {
        return blocked || ownershipWait || flowEnableInFlight ||
               (usePortal && (away || returning || (multiPeer && returnGuard) || localMouse != true));
    }

    [[nodiscard]] bool canRunAutoUpdate(bool edgeTestOnly, bool usePortal, bool portalCompiledIn, bool hasStatus,
                                        std::optional<bool> pendingEnabledState) const noexcept {
        return !edgeTestOnly && usePortal && portalCompiledIn && !blocked && !flowEnableInFlight &&
               pendingEnabledState != true && hasStatus;
    }

    [[nodiscard]] bool canRetryManually(bool edgeTestOnly, bool usePortal, bool portalCompiledIn, bool portalActive,
                                        bool daemonConnected, bool daemonAvailable, bool flowEnabled,
                                        std::optional<bool> pendingEnabledState) const noexcept {
        return !edgeTestOnly && usePortal && portalCompiledIn && blocked && !portalActive && daemonConnected &&
               daemonAvailable && flowEnabled && !pendingEnabledState && !flowEnableInFlight;
    }

    void pause(bool shouldBlock) noexcept {
        if (shouldBlock)
            blocked = true;
        away = returning = ownershipWait = false;
    }

    void beginRetry() noexcept {
        waitingForSwitchAck = away = returning = ownershipWait = false;
        blocked = false;
        returnGuard = true;
    }

    void onFlowEnableSucceeded() noexcept {
        flowEnableInFlight = false;
        blocked = away = returning = ownershipWait = waitingForSwitchAck = false;
        returnGuard = true;
    }

    [[nodiscard]] RecoveryDisposition beginMultiPeerRecovery(bool usePortal, bool edgeTestOnly,
                                                             bool portalActive) noexcept {
        waitingForSwitchAck = false;
        away = false;
        returnGuard = true;
        if (!usePortal || edgeTestOnly || blocked)
            return RecoveryDisposition::NoPortalAction;
        if (!portalActive)
            return RecoveryDisposition::PauseRequired;
        returning = ownershipWait = true;
        return RecoveryDisposition::SuspendAndWait;
    }

    // Repeated peer return notifications can precede the HID probe or guard
    // completion. Preserve an active return after away was cleared; otherwise
    // a transient unknown probe incorrectly becomes a permanent manual pause.
    bool onPeerReturn(bool portalActive, bool portalHasArmed) noexcept {
        returning = (returning || away || !portalHasArmed) && portalActive && !blocked;
        away = false;
        waitingForSwitchAck = false;
        returnGuard = true;
        return returning;
    }

    void onSwitchDispatched(bool usePortal) noexcept {
        if (usePortal)
            away = true;
        waitingForSwitchAck = true;
    }

    // Returns true on the first transition into ownershipWait.
    bool onOwnershipUnconfirmed() noexcept {
        const bool newlyWaiting = !ownershipWait;
        ownershipWait = true;
        returnGuard = true;
        return newlyWaiting;
    }

    void onGuardReleased() noexcept { returnGuard = false; }

    RecoveryCompletion completeUnguardedRecovery() noexcept {
        RecoveryCompletion result;
        if (ownershipWait && !returnGuard) {
            ownershipWait = false;
            result.ownershipRecovered = true;
        }
        if (returning && !returnGuard) {
            returning = false;
            result.returnCompleted = true;
        }
        return result;
    }
};

}  // namespace logi::flow::ui
