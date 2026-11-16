#pragma once

#include "logi/flow/cli/ControlDispatcher.hpp"
#include "logi/flow/cli/ControlInput.hpp"
#include "logi/flow/cli/HidSwitchPolicy.hpp"
#include "logi/flow/cli/SocketUtil.hpp"
#include "logi/flow/lib/session/FlowSession.hpp"

namespace logi::flow::cli {

// One active-session control path for both connection directions. Protocol state
// is read from FlowSession, not mirrored in a bundle of mutable reference fields.
struct SessionControlHandler {
    int controlFd;
    const bool& controlEnabled;
    ControlInput& controlInput;
    ControlDispatcher& dispatcher;
    session::FlowSession& protocol;
    AsyncSessionWriter& transport;
    bool outbound;
    bool& unpairRequested;
    HidSwitchPolicy& switchPolicy;
    PersistedPeerState& peerState;
    const std::uint32_t& localKeyboardChannel;
    const Bytes& keyboardLinkTail;
    const std::string& localHostName;
    ClipboardSyncState& clipboardState;
    std::ostream& out;

    void process();

private:
    Bytes switchHost(const ControlSwitchRequest& request);
    Bytes apply(ControlAction action, const Args& tokens);
};

}  // namespace logi::flow::cli
