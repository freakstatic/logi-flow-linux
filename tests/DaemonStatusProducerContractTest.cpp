#include "logi/flow/cli/ControlDispatcher.hpp"
#include "logi/flow/ui/DaemonStatusModel.hpp"

#include <stdexcept>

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
    const cli::Bytes sessionKeyId(16, 'i');

    const auto produce = [&](bool connected, bool ready) {
        const cli::Bytes response = cli::formatControlStatusBody({
                                        .peerState = peer,
                                        .adState = advertising,
                                        .peerFlow = flow,
                                        .clipboardState = clipboard,
                                        .daemonStart = start,
                                        .localChannel = 0,
                                        .flowServiceEnabled = false,
                                        .isConnected = connected,
                                        .sessionReadyForUnpair = ready,
                                        .peerHostName = peer.peerHostName,
                                        .peerChannelKnown = true,
                                        .peerChannel = peer.peerChannel,
                                        .sessionFrames = 37,
                                        .sessionKeyId = sessionKeyId,
                                    }) +
                                    "\n";
        const auto parsed = ui::parseDaemonStatus(QString::fromStdString(response));
        if (!parsed)
            throw std::runtime_error("real daemon status response did not reach the UI model");
        return *parsed;
    };
    const auto status = produce(true, true);
    const auto topology = ui::peerTopology(status);
    if (!status.connected || !status.ready || !status.paired || status.flowEnabled || status.peerEnabled ||
        status.localChannel != 0 || status.peer.channel != 2 || status.sessionFrames != 37 ||
        status.peer.hostName != "windows-fixture" || status.peer.address != "192.0.2.2" || !status.clipboard.pending ||
        status.clipboard.id != "text-fixture" || status.clipboard.format != "text/plain" || !status.flow.move ||
        status.flow.move->sequence != 7 || status.flow.move->direction != 1 || status.flow.move->position != 0.25 ||
        !status.flow.acknowledgement || status.flow.acknowledgement->sequence != 8 ||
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
