#pragma once

#include "logi/flow/cli/CliClipboardAdapter.hpp"
#include "logi/flow/cli/HIDHostSwitcher.hpp"
#include "logi/flow/cli/PeerFlowState.hpp"
#include "logi/flow/cli/SocketUtil.hpp"
#include "logi/flow/session/FlowSession.hpp"

namespace logi::flow::cli {

struct SessionEffects {
    AsyncSessionWriter& transport;
    std::string localHost;
    PeerFlowState& flow;
    ClipboardSyncState& clipboard;
    HIDHostSwitcher& hid;
    const HidSwitchPolicy& switchPolicy;
    std::ostream& out;
    std::ostream& err;
    std::function<bool(const PersistedPeerState&)> save;
    std::function<void(const PersistedPeerState&)> forget;
    std::function<void(session::SessionEvent::Kind, const session::SessionSnapshot&)> lifecycle;
    std::function<void(const Bytes&)> learnKeyboard;
    std::function<void()> switchSignal;
    session::FlowSession* protocol = nullptr;
    std::function<void(const Bytes&)> localSettingsUpdated;

    bool operator()(const session::SessionAction& action);
};

}  // namespace logi::flow::cli
