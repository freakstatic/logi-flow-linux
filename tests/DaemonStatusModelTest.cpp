#include "logi/flow/ui/DaemonStatusModel.hpp"

#include <QCoreApplication>

#include <iostream>
#include <limits>
#include <stdexcept>

#ifdef FLOW_TEST_STATUS_PRODUCER
void testDaemonStatusProducerContract();
#endif

namespace {
namespace ui = logi::flow::ui;

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

ui::DaemonStatus parse(const QString& text) {
    auto status = ui::parseDaemonStatus(text);
    require(status.has_value(), "valid status response did not parse");
    return *status;
}

void defaultsAndConnectionFacts() {
    for (const auto* invalid : {"", "error unavailable", "connected=1", "okay connected=1"})
        require(!ui::parseDaemonStatus(invalid), "non-status response accepted");
    const auto empty = parse("ok\n");
    require(!empty.localMouse && parse("ok flowMouseLocal=1").localMouse == true &&
                parse("ok flowMouseLocal=0").localMouse == false && !parse("ok flowMouseLocal=unknown").localMouse,
            "mouse ownership must retain known/unknown distinctions for automatic arming");
    require(!empty.connected && !empty.ready && !empty.paired && !empty.advertising && !empty.pairing,
            "absent connection facts became true");
    require(empty.flowEnabled && empty.peerEnabled && empty.peer.enabled && !empty.localChannel &&
                !empty.peer.channel && empty.sessionFrames == 0 && empty.advertiseRemaining.count() == 0,
            "legacy default values changed");
    require(!ui::peerTopology(empty).primary && !ui::peerTopology(empty).showBridge, "empty snapshot invented a peer");
    for (int mask = 0; mask < 8; ++mask) {
        const bool connected = mask & 1;
        const bool ready = mask & 2;
        const bool paired = mask & 4;
        const auto status =
            parse(QString("ok connected=%1 ready=%2 paired=%3").arg(int(connected)).arg(int(ready)).arg(int(paired)));
        require(status.connected == connected && status.ready == ready && status.paired == paired,
                "transport, readiness and pairing were conflated");
    }
    const auto legacy = parse("ok enabled=false flowEnabled=0 advertising=1 pairing=1 advertiseRemainingMs=30000");
    require(!legacy.peerEnabled && !legacy.peer.enabled && !legacy.flowEnabled && legacy.advertising &&
                legacy.pairing && legacy.advertiseRemaining.count() == 30000,
            "legacy enablement or advertising fields changed");
    const auto explicitPeer = parse("ok enabled=false peerEnabled=true");
    require(explicitPeer.peerEnabled && !explicitPeer.peer.enabled, "peerEnabled alias precedence changed");
    const auto wrongGrammar = parse("ok connected=true flowEnabled=true peerEnabled=1");
    require(!wrongGrammar.connected && !wrongGrammar.flowEnabled && !wrongGrammar.peerEnabled,
            "control flag grammar changed");
}

void typedChannelsAndNumbers() {
    for (quint32 value : {0u, 1u, 2u, 255u}) {
        const auto status = parse(QString("ok flowChannel=%1 peerChannel=%1").arg(value));
        require(status.localChannel == value && status.peer.channel == value, "zero-based channel changed");
        require(ui::channelText(status.localChannel) == QString::number(value) &&
                    ui::easySwitchChannelText(status.localChannel) == QString::number(value + 1),
                "Easy-Switch label conversion changed model channel values");
    }
    for (const auto* invalid : {"unknown", "", "-1", "256", "4294967295", "bad"}) {
        const auto status = parse(QString("ok flowChannel=%1 peerChannel=%1").arg(invalid));
        require(!status.localChannel && !status.peer.channel && ui::channelText(status.peer.channel) == "unknown" &&
                    ui::easySwitchChannelText(status.localChannel, "—") == "—",
                "invalid channel was not unknown");
    }
    const auto wide = parse("ok sessionFrames=18446744073709551615 advertiseRemainingMs=9223372036854775807");
    require(wide.sessionFrames == std::numeric_limits<quint64>::max() &&
                wide.advertiseRemaining.count() == std::numeric_limits<qint64>::max(),
            "wide counters were truncated");
    const auto invalid = parse("ok sessionFrames=-1 advertiseRemainingMs=-1");
    require(invalid.sessionFrames == 0 && invalid.advertiseRemaining.count() == 0,
            "negative numeric metadata accepted");
    const auto overflow = parse("ok sessionFrames=18446744073709551616 advertiseRemainingMs=9223372036854775808");
    require(overflow.sessionFrames == 0 && overflow.advertiseRemaining.count() == 0, "overflow metadata accepted");
}

void topologySelection() {
    const auto status = parse(
        "ok connected=1 paired=1 peer=legacy peerAddress=192.0.2.99 peerChannel=1 "
        "peerCount=4 peer0.host=idle peer0.address=192.0.2.1 peer0.channel=0 peer0.enabled=false "
        "peer1.host=active peer1.address=192.0.2.2 peer1.channel=2 peer1.connected=1 "
        "peer2.host=active peer2.address=192.0.2.2 peer2.channel=2 peer2.connected=1 "
        "peer3.host=third peer3.channel=1");
    const auto topology = ui::peerTopology(status);
    require(topology.primary && topology.primary->hostName == "active" && topology.primary->address == "192.0.2.2" &&
                topology.primary->channel == 2 && topology.primary->connected,
            "connected peer was not selected first");
    require(topology.secondary && topology.secondary->hostName == "idle" && !topology.secondary->enabled &&
                topology.showBridge,
            "secondary peer order/state changed");
    const auto duplicateOnly = parse("ok peerCount=2 peer0.host=peer peer0.channel=0 peer1.host=peer peer1.channel=0");
    require(!ui::peerTopology(duplicateOnly).secondary, "duplicate identity created a second peer card");
    const auto noConnected = parse("ok peerCount=2 peer0.address=192.0.2.1 peer1.host=second");
    require(ui::peerTopology(noConnected).primary->address == "192.0.2.1", "first-peer fallback changed");
    const auto legacy = parse("ok paired=1 peer=legacy peerAddress=192.0.2.9 peerChannel=0 enabled=false");
    require(ui::peerTopology(legacy).primary->hostName == "legacy" && ui::peerTopology(legacy).primary->channel == 0 &&
                !ui::peerTopology(legacy).primary->enabled,
            "legacy top-level peer fallback changed");
    require(ui::peerTopology(parse("ok peerCount=3 peer=legacy")).primary->hostName == "legacy",
            "empty indexed table suppressed the legacy fallback");
}

void sparseAndCorruptTables() {
    // This would require billions of iterations in the old widget parser.
    const auto sparse = parse(
        "ok peerCount=2147483647 peer0.host=first peer2000000000.host=last "
        "peer2000000000.connected=1 peer-1.host=negative peer2147483647.host=outside peer0.unknown=ignored");
    require(sparse.peers.size() == 2 && sparse.peers[0].hostName == "first" && sparse.peers[1].hostName == "last" &&
                ui::peerTopology(sparse).primary->hostName == "last",
            "sparse table ordering/bounds changed");
    for (const auto* count : {"-1", "bad", "2147483648", "0"}) {
        const auto status = parse(QString("ok peerCount=%1 peer0.host=ignored peer=legacy").arg(count));
        require(status.peers.empty() && ui::peerTopology(status).primary->hostName == "legacy",
                "invalid peer count accepted");
    }
    require(parse("ok peer0.host=ignored").peers.empty(), "indexed peers without peerCount were accepted");
}

void snapshotEventsAndIdentity() {
    ui::DaemonStatusModel model;
    require(!model.hasStatus() && !model.inferredPeerSide(), "new model already has a status");
    auto status = parse(
        "ok connected=1 paired=1 peer=peer peerAddress=192.0.2.1 flowChannel=0 peerChannel=2 "
        "sessionKeyId=synthetic clipboardPending=1 clipboardId=clip clipboardFormat=file "
        "peerFlow.seq=7 peerFlow.direction=0 peerFlow.position=0.25 peerFlow.ackSeq=8 peerFlow.ackTarget=2");
    auto events = model.accept(status);
    require(model.hasStatus() && !events.move && events.acknowledgement && events.acknowledgement->sequence == 8,
            "initial movement suppression or ACK handling changed");
    require(model.status().flow.move && model.status().flow.move->direction == 0 &&
                model.peerSessionIdentity() == "peer\n192.0.2.1\nsynthetic" && model.status().clipboard.pending &&
                model.status().clipboard.id == "clip" && model.status().clipboard.format == "file",
            "clipboard identity/metadata or initial placement lost");
    for (int render = 0; render < 3; ++render) {
        static_cast<void>(model.status());
        static_cast<void>(model.topology());
    }
    events = model.accept(status);
    require(!events.move && !events.acknowledgement, "snapshot re-render/poll replayed events");
    status.flow.move->sequence = 9;
    status.flow.acknowledgement->sequence = 10;
    events = model.accept(status);
    require(events.move && events.move->sequence == 9 && events.acknowledgement, "new movement/ACK was not delivered");
    status.flow = {};
    model.accept(status);
    status.flow.move = logi::flow::control::FlowMove{9, 1, 0.5};
    status.flow.acknowledgement = logi::flow::control::SwitchAcknowledgement{10, 2};
    events = model.accept(status);
    require(!events.move && !events.acknowledgement, "missing fields reset event cursors");
    status.flow.move->sequence = 1;
    require(model.accept(status).move.has_value(), "daemon sequence restart was ignored");
    status.sessionKeyId = "replacement";
    model.accept(status);
    require(model.peerSessionIdentity().endsWith("\nreplacement"), "new session did not change clipboard identity");
    ui::DaemonStatusModel initiallyIdle;
    initiallyIdle.accept(parse("ok"));
    require(initiallyIdle.accept(status).move.has_value(), "first movement after an idle status was suppressed");
    model.accept(
        parse("ok peer=legacy peerAddress=192.0.2.99 sessionKeyId=indexed-session peerCount=2 "
              "peer0.host=idle peer1.host=active peer1.address=192.0.2.2 peer1.connected=1"));
    require(model.peerSessionIdentity() == "active\n192.0.2.2\nindexed-session",
            "clipboard identity did not use the selected primary peer");
}

void placementInference() {
    ui::DaemonStatusModel model;
    for (quint32 local : {0u, 1u, 2u}) {
        for (quint32 remote : {0u, 1u, 2u}) {
            model.accept(parse(QString("ok paired=1 flowChannel=%1 peerChannel=%2").arg(local).arg(remote)));
            require(model.inferredPeerSide() ==
                        (remote < local ? ui::HorizontalPeerSide::Left : ui::HorizontalPeerSide::Right),
                    "channel-based placement fallback changed");
        }
    }
    model.accept(parse("ok paired=1 flowChannel=unknown"));
    require(model.inferredPeerSide() == ui::HorizontalPeerSide::Right, "paired unknown-channel fallback changed");
    model.accept(parse("ok paired=0 flowChannel=0 peerChannel=0"));
    require(!model.inferredPeerSide(), "unpaired equal channels invented a placement");
}

void lostStatusAndRecovery() {
    ui::DaemonStatusModel model;
    model.connectionLost();
    require(!model.hasStatus() && !model.status().daemonAvailable, "loss invented a status snapshot");
    auto status = parse(
        "ok connected=1 ready=1 paired=1 flowMouseLocal=1 flowChannel=0 "
        "peer=active peerAddress=192.0.2.2 peerChannel=2 peerCount=2 "
        "peer0.host=idle peer0.address=192.0.2.1 peer0.channel=1 "
        "peer1.host=active peer1.address=192.0.2.2 peer1.channel=2 peer1.connected=1 "
        "advertising=1 pairing=1 advertiseRemainingMs=30000 sessionFrames=10 sessionKeyId=synthetic "
        "clipboardPending=1 clipboardId=synthetic clipboardFormat=file "
        "peerFlow.seq=7 peerFlow.direction=0 peerFlow.position=0.25 peerFlow.ackSeq=8 peerFlow.ackTarget=2");
    model.accept(status);
    model.connectionLost();
    model.connectionLost();  // Repeated failures must not lose identity/order or change the baseline policy.
    const auto& lost = model.status();
    require(model.hasStatus() && !lost.daemonAvailable && !lost.connected && !lost.ready && lost.paired &&
                !lost.advertising && !lost.pairing && lost.advertiseRemaining.count() == 0 && !lost.localMouse &&
                lost.sessionFrames == 0 && lost.sessionKeyId.isEmpty() && !lost.clipboard.pending &&
                lost.clipboard.id.isEmpty() && !lost.flow.move && !lost.flow.acknowledgement,
            "connection loss retained live session facts or discarded pairing");
    require(!lost.peer.connected && !lost.peers[1].connected && !model.topology().showBridge &&
                model.primaryPeer().hostName == "active" && model.topology().secondary->hostName == "idle" &&
                !model.topology().primary->connected && !model.topology().secondary->connected &&
                lost.localChannel == 0 && model.primaryPeer().channel == 2,
            "loss retained indexed connectivity or reordered the cards/changed channel metadata");
    status.flow.move->sequence = 9;
    status.flow.acknowledgement->sequence = 10;
    const auto baseline = model.accept(status);
    require(model.status().daemonAvailable && model.status().connected && model.status().ready &&
                model.topology().showBridge && !baseline.move && !baseline.acknowledgement,
            "recovery failed to restore status or replayed movement/ACK accumulated while unavailable");
    status.flow.move->sequence = 11;
    require(model.accept(status).move.has_value(), "recovery permanently suppressed subsequent live movements");
    auto offline = status;
    offline.connected = offline.ready = offline.peer.connected = false;
    offline.peers[1].connected = false;
    model.accept(offline);
    require(model.status().daemonAvailable && model.status().paired && !model.status().connected &&
                !model.topology().showBridge,
            "saved disconnected pairing invented an active bridge");
}

void indexedSessionsAndEventSources() {
    const QString prefix =
        "ok protocolVersion=2 capabilities=multi-peer daemonInstance=daemon-a "
        "selectedPeerId=B flowMouseLocal=1 peerCount=2 ";
    const QString a =
        "peer0.id=A peer0.hostHex=416c706861204465736b peer0.address=192.0.2.1 peer0.channel=1 "
        "peer0.enabled=true peer0.paired=1 peer0.connected=1 peer0.ready=1 peer0.connection=10 "
        "peer0.sessionKeyId=key-a peer0.sessionFrames=123 peer0.clipboardPending=1 peer0.clipboardId=same "
        "peer0.peerFlow.seq=1 peer0.peerFlow.direction=0 peer0.peerFlow.position=0.2 "
        "peer0.peerFlow.ackSeq=1 peer0.peerFlow.ackTarget=1 peer0.ackRequestId=42 ";
    const QString b =
        "peer1.id=B peer1.host=Beta peer1.address=192.0.2.2 peer1.channel=2 "
        "peer1.enabled=true peer1.paired=1 peer1.connected=1 peer1.ready=0 peer1.connection=20 "
        "peer1.sessionKeyId=key-b peer1.sessionFrames=456 peer1.clipboardPending=1 peer1.clipboardId=same "
        "peer1.peerFlow.seq=1 peer1.peerFlow.direction=1 peer1.peerFlow.position=0.7 "
        "peer1.peerFlow.ackSeq=1 peer1.peerFlow.ackTarget=2 peer1.ackRequestId=99 ";
    auto status = parse(prefix + a + b +
                        "handoffPeerId=A handoffConnection=10 handoffRequestId=42 "
                        "handoffPending=1 removalPending=1");
    require(status.multiPeer() && status.localMouse == true && status.handoffPeerId == "A" &&
                status.handoffConnection == "10" && status.handoffRequestId == 42 && status.handoffPending &&
                status.removalPending,
            "v2 handoff, pending operations or global ownership lost");
    require(status.peers.size() == 2 && status.findPeer("A")->hostName == "Alpha Desk" &&
                status.findPeer("A")->sessionFrames == 123 && status.findPeer("B")->sessionFrames == 456 &&
                status.findPeer("A")->switchable() && !status.findPeer("B")->switchable(),
            "indexed identity, readiness or session counters borrowed another peer's view");
    require(ui::peerTopology(status).primary->id == "A" && ui::peerTopology(status).secondary->id == "B",
            "selected peer reordered stable cards");
    ui::DaemonStatusModel model;
    require(model.accept(status).peers.empty(), "new indexed sessions replayed historical movements/ACKs");
    auto next = parse(prefix + a + b +
                      "peer0.peerFlow.seq=2 peer0.peerFlow.ackSeq=2 peer1.peerFlow.seq=2 peer1.peerFlow.ackSeq=2");
    auto events = model.accept(next);
    require(events.peers.size() == 2 && events.peers[0].peerId == "A" && events.peers[0].connection == "10" &&
                events.peers[0].ackRequestId == 42 && events.peers[1].peerId == "B" &&
                events.peers[1].ackRequestId == 99 && !events.move && !events.acknowledgement,
            "source-qualified event cursors mixed peer/session/request metadata");
    auto reversed = prefix + QString(b).replace("peer1.", "peer0.") + QString(a).replace("peer0.", "peer1.") +
                    "peer0.peerFlow.seq=2 peer0.peerFlow.ackSeq=2 peer1.peerFlow.seq=2 peer1.peerFlow.ackSeq=2";
    require(model.accept(parse(reversed)).peers.empty() && model.primaryPeer().id == "A",
            "status reorder replayed events or swapped peer identity");
    events = model.accept(parse(prefix + a + b + "peer0.peerFlow.seq=3 peer0.peerFlow.ackSeq=3 peer1.connection=21"));
    require(events.peers.size() == 1 && events.peers[0].peerId == "A",
            "B reconnect reset A's cursor or replayed B's prior session");
    auto restart = parse(prefix + a + b + "daemonInstance=daemon-b");
    require(model.accept(restart).peers.empty(), "daemon restart replayed old session events");
    model.connectionLost();
    require(!model.status().findPeer("A")->ready && model.status().findPeer("A")->connection.isEmpty() &&
                !model.status().findPeer("A")->clipboard.pending && !model.primaryPeer().ready &&
                !model.status().handoffPending && !model.status().removalPending,
            "lost daemon retained indexed live session authority");
    require(model.accept(restart).peers.empty(), "recovered indexed status replayed movements");
    for (const auto& corrupt : {prefix + a + b + "peer1.id=A", prefix + a + b + "peer0.id=bad=syntax",
                                prefix + a + b + "peerCount=3", prefix + a + b + "peerCount=1",
                                prefix + "peerCount=1 peer0.host=missing-id", prefix + "peerCount=0 daemonInstance="})
        require(!ui::parseDaemonStatus(corrupt), "ambiguous/incomplete indexed contract was accepted");
    require(!parse("ok protocolVersion=2 peerCount=0").multiPeer(),
            "protocol version alone invented multi-peer capability");
}

void nativeTargetedRemovalCommands() {
    const QString base =
        "ok protocolVersion=2 capabilities=multi-peer daemonInstance=test peerCount=2 selectedPeerId=B "
        "peer0.id=A peer0.host=Alpha peer0.paired=1 peer0.connected=1 peer0.connection=10 "
        "peer1.id=B peer1.host=Beta peer1.paired=1 peer1.connected=0 peer1.connection=stale";
    const auto status = parse(base);
    require(ui::targetedPeerCommand(status, "unpair", "A") == "unpair peer-id=A connection=10\n",
            "connected native removal did not pin the target connection");
    require(ui::targetedPeerCommand(status, "unpair", "B") == "unpair peer-id=B\n",
            "offline native removal required or reused a stale connection");
    require(ui::targetedPeerCommand(status, "peer-disable", "A") == "peer-disable peer-id=A\n" &&
                ui::targetedPeerCommand(status, "peer-enable", "B") == "peer-enable peer-id=B\n",
            "per-card enablement followed selected-peer status instead of explicit identity");
    require(!ui::targetedPeerCommand(status, "unpair", "unknown") && !ui::targetedPeerCommand(status, "forget", "A") &&
                !ui::targetedPeerCommand(parse(base + " removalPending=1"), "unpair", "A") &&
                !ui::targetedPeerCommand(parse(base + " peer0.connection="), "unpair", "A") &&
                !ui::targetedPeerCommand(parse("ok paired=1 peer=legacy"), "unpair", "A"),
            "ambiguous/unsupported/stale removal fell back to local forget or another peer");
}
}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    try {
        defaultsAndConnectionFacts();
        typedChannelsAndNumbers();
        topologySelection();
        sparseAndCorruptTables();
        snapshotEventsAndIdentity();
        placementInference();
        lostStatusAndRecovery();
        indexedSessionsAndEventSources();
        nativeTargetedRemovalCommands();
#ifdef FLOW_TEST_STATUS_PRODUCER
        testDaemonStatusProducerContract();
#endif
    } catch (const std::exception& error) {
        std::cerr << "Daemon status model test failed: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
