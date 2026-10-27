
#pragma once

#include "logi/flow/cli/ClipboardSyncState.hpp"
#include "logi/flow/cli/ControlDispatcher.hpp"
#include "logi/flow/cli/ControlInput.hpp"
#include "logi/flow/cli/PeerState.hpp"
#include "logi/flow/cli/SessionReadiness.hpp"
#include "logi/flow/cli/HidSwitchPolicy.hpp"
#include "logi/flow/session/FlowSession.hpp"

#include <cstdint>
#include <functional>
#include <iosfwd>
#include <string>

namespace logi::flow::cli {

struct SessionControlHandler {
    int controlFd;
    const bool& controlEnabled;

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
    int& sock;

    logi::flow::cli::PersistedPeerState& peerState;
    std::uint32_t& lastSettingsCounter;

    const int& localChannel;
    const std::uint32_t& localKeyboardChannel;
    const Bytes& keyboardLinkTail;
    const std::string& localHostName;
    const Bytes& bootstrapKeyId;
    const Bytes& bootstrapKey;
    ClipboardSyncState& clipboardState;

    ControlDispatcher& dispatcher;

    std::ostream& out;

    std::function<bool(const logi::flow::cli::PersistedPeerState&)> saveKnownPeerState;
    std::function<bool(std::uint32_t, float, int, bool, HidSwitchPolicy, std::string*)> sendInitiateFlowCommand;

    ControlInput controlInput{};
    session::FlowSession* protocol = nullptr;

    void process();
};

}  // namespace logi::flow::cli
