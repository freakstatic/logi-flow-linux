
#pragma once

#include "logi/flow/cli/ClipboardSyncState.hpp"
#include "logi/flow/cli/ControlDispatcher.hpp"
#include "logi/flow/cli/ControlInput.hpp"
#include "logi/flow/cli/PeerState.hpp"  // PersistedPeerState
#include "logi/flow/cli/SessionReadiness.hpp"
#include "logi/flow/cli/HidSwitchPolicy.hpp"

#include <cstdint>
#include <functional>
#include <iosfwd>
#include <string>

namespace logi::flow::cli {

// In-session control request handler.  Accepts pending control
// clients while an inbound Flow session is active, dispatches through
// ControlDispatcher, and applies deferred actions against the active
// session state (connected, sock, session keys, counters, etc.).
struct SessionControlHandler {
    // --- socket + flags ---
    int controlFd;
    const bool& controlEnabled;

    // --- active session state (read+write via dispatcher) ---
    bool& connected;
    bool& unpairRequested;
    SessionReadiness& readiness;
    const std::string& peerHostName;
    const bool& peerChannelKnown;
    const std::uint32_t& peerChannel;
    const std::uint32_t& peerKeyboardChannel;
    const int& sessionFrames;
    const Bytes& sessionKeyId;
    const Bytes& sessionKey;
    int& sock;  // used to write Settings / clipboard frames back to peer

    // --- session counters / persisted state ---
    logi::flow::cli::PersistedPeerState& peerState;
    std::uint32_t& lastSettingsCounter;

    // --- crypto + config ---
    const int& localChannel;
    const std::uint32_t& localKeyboardChannel;
    const Bytes& keyboardLinkTail;
    const std::string& localHostName;
    const Bytes& bootstrapKeyId;
    const Bytes& bootstrapKey;
    ClipboardSyncState& clipboardState;

    // --- dispatcher ---
    ControlDispatcher& dispatcher;

    // --- output stream ---
    std::ostream& out;

    // --- callbacks supplied by the daemon runtime ---
    std::function<bool(const logi::flow::cli::PersistedPeerState&)> saveKnownPeerState;
    std::function<bool(std::uint32_t, float, int, bool, HidSwitchPolicy, std::string*)> sendInitiateFlowCommand;

    ControlInput controlInput{};

    // Main entry point. Advances pending nonblocking control clients. No-op if
    // `controlEnabled` is false.
    void process();
};

}  // namespace logi::flow::cli
