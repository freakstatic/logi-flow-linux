#include "logi/flow/cli/ControlDispatcher.hpp"
#include "logi/flow/ui/DaemonStatusModel.hpp"

#include <sstream>
#include <stdexcept>

// Exercise the actual daemon status producer, not a second handwritten list of
// field spellings. Only dispatch "status": no sockets, HID or desktop access.
void testDaemonStatusProducerContract() {
    namespace cli = logi::flow::cli;
    namespace ui = logi::flow::ui;
    cli::PersistedPeerState peer;
    peer.valid = peer.confirmed = true;
    peer.peerHostName = "windows-fixture";
    peer.peerAddress = "192.0.2.2";
    peer.peerChannel = 2;
    peer.enabled = false;
    cli::AdvertisingState advertising;
    cli::PeerFlowState flow;
    flow.seen = flow.ackSeen = true;
    flow.seq = 7;
    flow.direction = 1;
    flow.position = 0.25f;
    flow.ackSeq = 8;
    flow.ackTarget = 2;
    cli::ClipboardSyncState clipboard;
    clipboard.remotePending = true;
    clipboard.remoteClipboardId = "text-fixture";
    clipboard.remoteFormat = "text/plain";
    const auto start = cli::Clock::now();
    const int channel = 0;
    const cli::Bytes bootstrapId, bootstrapKey;
    std::string error;
    const std::string localHost = "linux-fixture";
    const std::string address = "192.0.2.2";
    const std::string broadcast = "192.0.2.255";
    const std::string unusedPath;
    cli::PeerConnectionState connection{
        .reconnectEnabled = true, .savedPeerPresenceEnabled = true, .savedPeerReconnectEnabled = true};
    bool flowEnabled = false;
    const bool manual = true, noReconnect = false;
    std::ostringstream output;
    cli::UdpSender udp{channel, bootstrapId, bootstrapKey, error, localHost, broadcast};
    cli::ControlDispatcher dispatcher{
        .peerState = peer,
        .adState = advertising,
        .peerFlow = flow,
        .clipboardState = clipboard,
        .udp = udp,
        .daemonStart = start,
        .localChannel = channel,
        .removeGuardFile = unusedPath,
        .stateFile = unusedPath,
        .lastPeerFile = unusedPath,
        .peerAddress = address,
        .broadcastAddress = broadcast,
        .flowServiceEnabled = flowEnabled,
        .connection = connection,
        .manualAdvertise = manual,
        .noReconnect = noReconnect,
        .out = output,
        .scanFromDaemon = {},
        .reloadDeviceSettings = {},
        .handleDeviceSettings = {},
    };
    const auto produce = [&](bool connected, bool ready) {
        const auto response = dispatcher.handleServerControl({"status"}, connected, ready, peer.peerHostName, true,
                                                              peer.peerChannel, 37, cli::Bytes(16, 'i'), {}, {});
        const auto parsed = ui::parseDaemonStatus(QString::fromStdString(std::get<cli::Bytes>(response)));
        if (!parsed)
            throw std::runtime_error("real daemon status response did not reach the UI model");
        return *parsed;
    };
    const auto status = produce(true, true);
    const auto topology = ui::peerTopology(status);
    if (!status.connected || !status.ready || !status.paired || status.flowEnabled || status.peerEnabled ||
        status.localChannel != 0 || status.peer.channel != 2 || status.sessionFrames != 37 ||
        status.peer.hostName != "windows-fixture" || status.peer.address != "192.0.2.2" ||
        !status.clipboard.pending || status.clipboard.id != "text-fixture" || status.clipboard.format != "text/plain" ||
        !status.flow.move || status.flow.move->sequence != 7 || status.flow.move->direction != 1 ||
        status.flow.move->position != 0.25 || !status.flow.acknowledgement || status.flow.acknowledgement->sequence != 8 ||
        status.flow.acknowledgement->target != 2 || !topology.primary || topology.primary->channel != 2) {
        throw std::runtime_error("daemon producer and typed UI status contract disagree");
    }
    clipboard.remoteFileClipboardId = "files-fixture";
    const auto files = produce(false, false);
    if (files.connected || files.ready || !files.paired || !files.clipboard.pending ||
        files.clipboard.id != "files-fixture" || files.clipboard.format != "file") {
        throw std::runtime_error("file precedence/disconnected pairing contract changed");
    }
}
