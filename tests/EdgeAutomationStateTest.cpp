// SPDX-License-Identifier: GPL-2.0-or-later

#include "logi/flow/ui/EdgeAutomationState.hpp"

#include "TestSupport.hpp"

#include <iostream>

namespace {
using logi::flow::ui::EdgeAutomationState;
using logi::test::require;

void testInitialAndDispatchGuards() {
    EdgeAutomationState state;
    require(!state.edgeDispatchBlocked(true, false, true), "fresh portal state with local mouse should allow edge");
    require(state.edgeDispatchBlocked(true, false, false), "portal mode must block when local mouse is false");
    require(state.edgeDispatchBlocked(true, false, std::nullopt), "portal mode must block when local mouse is unknown");
    require(!state.edgeDispatchBlocked(false, false, std::nullopt), "evdev mode does not require portal mouse flag");

    state.returnGuard = true;
    require(!state.edgeDispatchBlocked(true, false, true), "single-peer portal guard is handled in helper");
    require(state.edgeDispatchBlocked(true, true, true), "multi-peer portal must block while returnGuard is set");

    state.onGuardReleased();
    require(!state.returnGuard, "guard release must clear returnGuard");
    require(!state.edgeDispatchBlocked(true, true, true), "multi-peer portal should dispatch once unguarded");
}

void testSwitchAndReturnLifecycle() {
    EdgeAutomationState state;
    state.onSwitchDispatched(true);
    require(state.away && state.waitingForSwitchAck, "portal switch must mark away and waitingForSwitchAck");
    require(state.edgeDispatchBlocked(true, false, true), "away state must block edges");

    require(state.onPeerReturn(true, true), "peer return on active portal must enter returning state");
    require(!state.away && !state.waitingForSwitchAck && state.returning && state.returnGuard,
            "peer return must clear away/ack and arm return guard");

    // Repeated return notification while already returning must preserve returning.
    require(state.onPeerReturn(true, true), "repeated peer return must keep returning active");

    auto completion = state.completeUnguardedRecovery();
    require(!completion.returnCompleted && state.returning, "returning must not complete while returnGuard is set");

    state.onGuardReleased();
    completion = state.completeUnguardedRecovery();
    require(completion.returnCompleted && !state.returning, "unguarded recovery must complete returning");
}

void testOwnershipAndMultiPeerRecovery() {
    EdgeAutomationState state;
    require(state.onOwnershipUnconfirmed(), "first unconfirmed ownership should report transition");
    require(!state.onOwnershipUnconfirmed(), "second unconfirmed ownership should not double-report");
    require(state.ownershipWait && state.returnGuard, "unconfirmed ownership must arm ownershipWait and returnGuard");
    require(state.edgeDispatchBlocked(true, false, true), "ownershipWait must block edge dispatch");

    state.onGuardReleased();
    const auto completion = state.completeUnguardedRecovery();
    require(completion.ownershipRecovered && !state.ownershipWait, "unguarded completion must clear ownershipWait");

    // Multi-peer recovery outcomes
    state.onSwitchDispatched(true);
    require(
        state.beginMultiPeerRecovery(false, false, true) == EdgeAutomationState::RecoveryDisposition::NoPortalAction,
        "evdev recovery should be NoPortalAction");
    require(!state.away && !state.waitingForSwitchAck && state.returnGuard,
            "evdev recovery must still clear away/ack and arm guard");

    state.onSwitchDispatched(true);
    require(state.beginMultiPeerRecovery(true, false, false) == EdgeAutomationState::RecoveryDisposition::PauseRequired,
            "inactive portal recovery must request pause rather than new consent");

    state.onSwitchDispatched(true);
    require(state.beginMultiPeerRecovery(true, false, true) == EdgeAutomationState::RecoveryDisposition::SuspendAndWait,
            "active portal recovery must suspend and wait");
    require(state.returning && state.ownershipWait && state.returnGuard,
            "active portal recovery must engage returning, ownershipWait, and returnGuard");
}

void testPauseRetryAndFlowEnable() {
    EdgeAutomationState state;
    state.away = true;
    state.returning = true;
    state.ownershipWait = true;
    state.pause(true);
    require(state.blocked && !state.away && !state.returning && !state.ownershipWait,
            "pause(true) must block and clear transient flags");
    require(!state.canRunAutoUpdate(false, true, true, true, std::nullopt),
            "blocked state must suppress automatic updates");
    require(state.canRetryManually(false, true, true, false, true, true, true, std::nullopt),
            "blocked inactive portal with healthy daemon must allow manual retry");

    state.beginRetry();
    require(!state.blocked && state.returnGuard && !state.waitingForSwitchAck,
            "beginRetry must clear blocked and arm returnGuard");
    require(state.canRunAutoUpdate(false, true, true, true, std::nullopt),
            "after retry automatic updates should be permitted");

    state.blocked = true;
    state.flowEnableInFlight = true;
    state.waitingForSwitchAck = true;
    require(!state.canRunAutoUpdate(false, true, true, true, std::nullopt),
            "in-flight flow enable must suppress auto update");
    state.onFlowEnableSucceeded();
    require(!state.flowEnableInFlight && !state.blocked && !state.waitingForSwitchAck && state.returnGuard,
            "flow enable success must clear lockout flags and arm returnGuard");
}

}  // namespace

int main() {
    try {
        testInitialAndDispatchGuards();
        testSwitchAndReturnLifecycle();
        testOwnershipAndMultiPeerRecovery();
        testPauseRetryAndFlowEnable();
    } catch (const std::exception& ex) {
        std::cerr << "EdgeAutomationStateTest failed: " << ex.what() << '\n';
        return 1;
    }
    return 0;
}
