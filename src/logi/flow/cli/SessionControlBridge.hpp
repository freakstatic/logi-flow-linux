#pragma once

#include "logi/flow/session/FlowSession.hpp"

namespace logi::flow::cli {

inline void importControlState(session::FlowSession& protocol, const session::PeerState& peer,
                               std::uint32_t keyboardChannel, const lib::Bytes& tail, std::uint32_t counter) {
    protocol.updateHostState({
        .peer = peer,
        .localKeyboardChannel = keyboardChannel,
        .keyboardLinkTail = tail,
        .keyboardIdentity = lib::configuredKeyboardIdentity(),
        .keyboardSerialIdentity = {},
        .lastSettingsCounter = counter,
    });
}

inline lib::Bytes applySessionSettings(session::FlowSession& protocol, session::PeerState& peer, std::uint32_t& counter,
                                       std::optional<bool> enabled,
                                       std::optional<std::uint32_t> explicitCounter = std::nullopt) {
    const auto apply = [&]() -> core::Result<session::PeerSettingsOutcome> {
        if (enabled)
            return protocol.updatePeerSettings(*enabled, explicitCounter);
        const auto refreshed = protocol.refreshSettings();
        if (!refreshed)
            return refreshed.error();
        return session::PeerSettingsOutcome::Applied;
    };
    const auto result = apply();
    peer = protocol.snapshot().peer;
    counter = protocol.snapshot().lastSettingsCounter;
    if (!result)
        return "error " + result.error().message() + "\n";
    if (result.value() == session::PeerSettingsOutcome::AppliedButNotPersisted)
        return "error peer Settings sent but failed to persist peer state; runtime setting applied\n";
    return "ok SettingsPacket sent\n";
}

}  // namespace logi::flow::cli
