#pragma once

#include "logi/flow/cli/AdvertisingState.hpp"
#include "logi/flow/cli/CliTypes.hpp"
#include "logi/flow/cli/ClipboardSyncState.hpp"
#include "logi/flow/cli/ControlAction.hpp"
#include "logi/flow/cli/PeerFlowState.hpp"
#include "logi/flow/cli/PeerState.hpp"

#include <cstdint>
#include <iosfwd>
#include <string_view>

namespace logi::flow::cli {

struct ControlStatusView {
    const PersistedPeerState& peerState;
    const AdvertisingState& adState;
    const PeerFlowState& peerFlow;
    const ClipboardSyncState& clipboardState;
    Clock::time_point daemonStart;
    std::uint32_t localChannel{0};
    bool flowServiceEnabled{false};
    bool isConnected{false};
    bool sessionReadyForUnpair{false};
    std::string_view peerHostName;
    bool peerChannelKnown{false};
    std::uint32_t peerChannel{0};
    int sessionFrames{0};
    const Bytes& sessionKeyId;
};

void appendPeerSessionStatusFields(std::ostream& out, std::string_view prefix, int sessionFrames,
                                   const Bytes& sessionKeyId, const ClipboardSyncState& clipboardState,
                                   const PeerFlowState& peerFlow);

Bytes formatControlStatusBody(const ControlStatusView& view);

ControlDispatchResult handleClipboardControl(const Args& tokens, ClipboardSyncState& clipboardState, std::ostream& out);

}
