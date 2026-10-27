
#pragma once

#include "logi/flow/session/FlowSession.hpp"

#include "logi/flow/cli/ClipboardSyncState.hpp"
#include "logi/flow/cli/ControlDispatcher.hpp"
#include "logi/flow/cli/ControlInput.hpp"
#include "logi/flow/cli/OutboundSessionState.hpp"
#include "logi/flow/cli/PeerState.hpp"

#include <cstdint>
#include <functional>
#include <iosfwd>
#include <string>

namespace logi::flow::cli {

struct PreSessionControlHandler {
    int controlFd;
    const bool& controlEnabled;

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

    logi::flow::cli::PersistedPeerState& peerState;
    ControlDispatcher& dispatcher;

    const int& localChannel;
    const std::uint32_t& localKeyboardChannel;
    const Bytes& keyboardLinkTail;
    const std::string& localHostName;
    const Bytes& bootstrapKeyId;
    const Bytes& bootstrapKey;
    const std::int64_t& initiateFlowRetryMs;
    ClipboardSyncState& clipboardState;

    std::ostream& out;
    std::ostream& err;

    std::function<bool(const logi::flow::cli::PersistedPeerState&)> saveKnownPeerState;
    std::function<void(const HidSwitchPolicy&)> optimisticSwitchToPeerSlot;
    std::function<Bytes(const session::SwitchRequest&, const HidSwitchPolicy&)> requestSwitch{};

    ControlInput controlInput{};
    session::FlowSession* protocol = nullptr;

    void process();
};

}  // namespace logi::flow::cli
