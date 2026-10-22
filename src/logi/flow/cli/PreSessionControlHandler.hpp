
#pragma once

#include "logi/flow/cli/ClipboardSyncState.hpp"
#include "logi/flow/cli/ControlDispatcher.hpp"
#include "logi/flow/cli/ControlInput.hpp"
#include "logi/flow/cli/OutboundSessionState.hpp"
#include "logi/flow/cli/PeerState.hpp"  // PersistedPeerState

#include <cstdint>
#include <functional>
#include <iosfwd>
#include <string>

namespace logi::flow::cli {

// Pre-session control request handler.  Accepts a control client
// before any inbound session is established, dispatches through
// ControlDispatcher, and applies deferred actions against the
// pre-session outbound state.
struct PreSessionControlHandler {
    // --- socket + flags ---
    int controlFd;
    const bool& controlEnabled;

    // --- pre-session outbound state (read+write via dispatcher) ---
    bool& outSessionActive;
    bool& outUnpairRequested;
    int& outSessionSockFd;
    Bytes& outSessionKeyId;
    Bytes& outSessionKey;
    SessionReadiness& readiness;
    bool& outPendingInitiateFlow;
    HidSwitchPolicy& outPendingHidPolicy;
    int& outSessionFrames;
    std::string& outPeerHostName;
    bool& outPeerChannelKnown;
    std::uint32_t& outPeerChannelSt;
    std::uint32_t& outPeerKeyboardChannel;
    std::uint32_t& outLastSettingsCounterSt;
    std::optional<logi::flow::cli::OutboundSessionState::PendingSwitchRequest>& outPendingSwitchRequest;

    // --- long-lived refs ---
    logi::flow::cli::PersistedPeerState& peerState;
    ControlDispatcher& dispatcher;

    // --- crypto + config ---
    const int& localChannel;
    const std::uint32_t& localKeyboardChannel;
    const Bytes& keyboardLinkTail;
    const std::string& localHostName;
    const Bytes& bootstrapKeyId;
    const Bytes& bootstrapKey;
    const std::int64_t& initiateFlowRetryMs;
    ClipboardSyncState& clipboardState;

    // --- output streams ---
    std::ostream& out;
    std::ostream& err;

    // --- callback supplied by the daemon runtime ---
    std::function<bool(const logi::flow::cli::PersistedPeerState&)> saveKnownPeerState;
    std::function<void(const HidSwitchPolicy&)> optimisticSwitchToPeerSlot;

    ControlInput controlInput{};

    // Main entry point. Advances pending nonblocking control clients,
    // dispatches through ControlDispatcher, handles the
    // `defer:unpair / disable / enable / clipboard` response, and
    // writes the reply.  No-op if `controlEnabled` is false or no
    // client is pending.
    void process();
};

}  // namespace logi::flow::cli
