
#pragma once

#include "logi/flow/cli/AdvertisingState.hpp"
#include "logi/flow/cli/ClipboardSyncState.hpp"
#include "logi/flow/cli/CliDevice.hpp"
#include "logi/flow/cli/CliTypes.hpp"
#include "logi/flow/cli/CliPeers.hpp"   // Peer
#include "logi/flow/cli/PeerFlowState.hpp"
#include "logi/flow/cli/PeerConnectionState.hpp"
#include "logi/flow/cli/PeerState.hpp"  // PersistedPeerState
#include "logi/flow/cli/UdpSender.hpp"
#include "logi/flow/cli/ControlReply.hpp"
#include "logi/flow/cli/ControlAction.hpp"
#include "logi/flow/cli/ControlSwitchRequest.hpp"

#include <cstdint>
#include <functional>
#include <iosfwd>
#include <string>

namespace logi::flow::cli {

// Control-plane command dispatcher for status, advertise, scan,
// switch, unpair, disable, enable, and clipboard commands.
//
// The "advertise" sub-command owns the presence-broadcast sequence
// (advertising-window check + UdpSender presence send), and "unpair"
// clears state files through PeerState helpers.
struct ControlDispatcher {
    // --- refs to long-lived state in commandServePeer ---
    logi::flow::cli::PersistedPeerState& peerState;
    AdvertisingState& adState;
    PeerFlowState& peerFlow;
    ClipboardSyncState& clipboardState;
    UdpSender& udp;
    const logi::flow::cli::Clock::time_point& daemonStart;
    const int& localChannel;
    const std::string& removeGuardFile;
    const std::string& stateFile;
    const std::string& lastPeerFile;
    const std::string& peerAddress;  // cfg.peerAddress (saved peer from config)
    const std::string& broadcastAddress;
    bool& flowServiceEnabled;
    PeerConnectionState& connection;
    const bool& manualAdvertise;
    const bool& noReconnect;
    std::ostream& out;

    // Callback for the "scan" sub-command.
    std::function<PendingControlReply(int, bool, bool)> scanFromDaemon;
    std::function<Bytes()> reloadDeviceSettings;
    std::function<DeviceCommandResult(const Args&)> handleDeviceSettings;
    std::function<void(bool)> setFlowServiceEnabled{};
    // Explicit unpair only, after an active removal has been accepted. Not
    // shared with forced-pair/failed-pair peer-file cleanup.
    std::function<void()> unpairCleanup{};

    // Main entry point.  The per-session args
    // (isConnected, sessionReadyForUnpair, peerHostName, peerChannelKnown,
    // peerChannel, sessionFrames, sessionKeyId, sendSwitch) stay as parameters
    // because they vary between the two call sites
    // (processPreSessionControl vs. processControl) and don't belong
    // in the struct's long-lived state.
    //
    // Return a response, a nonblocking operation, or typed session work.
    // Switch options are parsed here once, before delegating execution.
    ControlDispatchResult handleServerControl(const logi::flow::cli::Args& tokens, bool isConnected, bool sessionReadyForUnpair,
                              const std::string& peerHostName, bool peerChannelKnown, std::uint32_t peerChannel,
                              int sessionFrames,
                               const Bytes& sessionKeyId, const std::function<Bytes(const ControlSwitchRequest&)>& sendSwitch,
                              const std::function<bool(std::string*)>& sendUnpair);
};

}  // namespace logi::flow::cli
