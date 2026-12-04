#include "logi/flow/cli/CliControlProtocol.hpp"
#include "logi/flow/cli/ControlInput.hpp"
#include "logi/flow/cli/PeerDaemon.hpp"
#include "logi/flow/lib/protocol/PlaintextPacket.hpp"

#include <fcntl.h>
#include <sys/socket.h>

#include <algorithm>
#include <array>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace cli = logi::flow::cli;
namespace s = logi::flow::session;
namespace w = logi::flow::lib;
using namespace std::chrono_literals;

namespace {
void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}
std::pair<cli::UniqueFd, cli::UniqueFd> sockets() {
    int pair[2];
    require(socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, pair) == 0, "socketpair failed");
    return {cli::UniqueFd(pair[0]), cli::UniqueFd(pair[1])};
}
w::Bytes readAvailable(int fd) {
    w::Bytes output;
    std::array<char, 8192> buffer;
    for (;;) {
        const auto n = recv(fd, buffer.data(), buffer.size(), MSG_DONTWAIT);
        if (n <= 0)
            return output;
        output.append(buffer.data(), static_cast<std::size_t>(n));
    }
}

struct Remote {
    s::SessionConfig config;
    cli::UniqueFd socket;
    std::unique_ptr<cli::AsyncSessionWriter> writer;
    std::unique_ptr<s::FlowSession> session;
    bool settingsSent = false;
    unsigned receivedSwitches = 0;
    unsigned heartbeatEchoes = 0;
    unsigned clipboardOffers = 0;
    std::vector<w::Bytes> settingsReceived;
    w::Bytes inspectionBuffer;
    bool stopped = false;

    Remote(cli::UniqueFd fd, const cli::PersistedPeerState& peer, const cli::ServeConfig& local,
           const w::Bytes& history, s::SessionTime now)
        : socket(std::move(fd)) {
        config.mode = s::SessionMode::SavedReconnect;
        config.localHostName = peer.peerHostName;
        config.localChannel = peer.peerChannel;
        config.localKeyboardChannel = peer.peerChannel;
        config.identity.device = w::hexToBytes("0102030405060708");
        config.bootstrapId = w::hexToBytes(local.bootstrapKeyIdHex);
        config.bootstrapKey = w::hexToBytes(local.bootstrapKeyHex);
        config.remoteAddress = "192.0.2.100";
        config.peer.valid = config.peer.confirmed = true;
        config.peer.peerHostName = local.localHostName;
        config.peer.peerAddress = config.remoteAddress;
        config.peer.peerChannel = static_cast<std::uint32_t>(local.localChannel);
        config.peer.localHostName = peer.peerHostName;
        config.peer.localChannel = peer.peerChannel;
        const auto codec = w::ProtocolContext::create(config.identity).value();
        const auto decoded = codec.settings(w::parseFarsPacketResult(history).value().payload).value();
        w::SettingsPacket own{
            .localHostName = config.localHostName,
            .localChannel = config.localChannel,
            .localKeyboardChannel = config.localKeyboardChannel,
            .peerHostName = {},
            .counter = decoded.counter,
            .templateRows = decoded.rows,
            .preferences = decoded.preferences,
        };
        config.localSettingsBody = codec.settingsBody(own).value();
        cli::AsyncSessionWriter::Limits limits;
        limits.flushOnEnqueue = false;
        writer = std::make_unique<cli::AsyncSessionWriter>(socket.get(), limits);
        session = std::make_unique<s::FlowSession>(config, [&](const s::SessionAction& action) {
            if (const auto* frame = std::get_if<s::SendFrame>(&action)) {
                if (frame->kind == s::SendFrame::Kind::Heartbeat)
                    ++heartbeatEchoes;
                return writer->queueFrame(frame->bytes);
            }
            if (const auto* event = std::get_if<s::SwitchDevice>(&action))
                if (event->source == s::SwitchDevice::Source::PeerInitiate)
                    ++receivedSwitches;
            if (const auto* clip = std::get_if<s::ClipboardPacket>(&action))
                if (clip->packet.klass == "ClipboardUpdatePacket")
                    ++clipboardOffers;
            return true;
        });
        require(bool(session->begin(now)), "remote start failed");
    }
    void pump(s::SessionTime now) {
        if (stopped)
            return;
        const auto input = readAvailable(socket.get());
        if (!input.empty()) {
            inspectionBuffer += input;
            w::Bytes raw;
            while (w::readOneFrame(&inspectionBuffer, &raw) == w::FrameReadStatus::Complete) {
                w::Frame frame;
                w::Bytes plaintext;
                if (!w::parseMarconiFrame(raw, &frame) || frame.keyId != session->sessionKeyId() ||
                    !w::decryptAesGcm(frame, session->sessionKey(), &plaintext))
                    continue;
                const auto outer = w::parsePlaintextFarsPacket(plaintext);
                if (outer.klass() != "DeviceDataPacket")
                    continue;
                const auto codec = w::ProtocolContext::create(config.identity).value();
                const auto packet = codec.devicePacket(outer.payload(), config.bootstrapId, config.bootstrapKey);
                if (packet && packet.value().klass == "SettingsPacket")
                    settingsReceived.push_back(packet.value().payload);
            }
            const auto progress = session->processInput(input, now);
            require(bool(progress), "remote input failed");
            if (progress.value() == s::SessionProgress::Closed) {
                stopped = true;
                return;
            }
        }
        if (!settingsSent && session->snapshot().peerChannelKnown) {
            require(bool(session->refreshSettings()), "remote Settings failed");
            settingsSent = true;
        }
        require(bool(session->advance(now, input.empty() ? s::TickMode::TransportIdle : s::TickMode::TransportBusy)),
                "remote tick failed");
        require(writer->flush(), "remote flush failed");
    }
    void inject(const w::Bytes& body, w::DevicePacketProfile profile) {
        const auto codec = w::ProtocolContext::create(config.identity).value();
        const auto frame = codec.deviceFrame(body, config.localChannel, profile, config.bootstrapId,
                                             config.bootstrapKey, session->sessionKeyId(), session->sessionKey());
        require(frame && writer->queueFrame(frame.value()) && writer->flush(), "remote injection failed");
    }
};

struct Harness {
    cli::ServeConfig config;
    cli::PersistedPeersState persisted;
    std::unique_ptr<cli::PeerDaemon> daemon;
    std::vector<std::unique_ptr<Remote>> remote;
    std::ostringstream output, errors;
    s::SessionTime now{s::Clock::now(), 100};
    w::Bytes history;
    bool saves = true;
    unsigned dials = 0;
    std::vector<std::string> hid;

    Harness(bool automatic = false, bool oneSaved = false, bool removedSecond = false, bool noSaved = false,
            bool vacantThirdRow = false) {
        config.localHostName = "linux";
        config.localChannel = 0;
        config.manualAdvertise = true;
        config.noReconnect = !automatic;
        config.runForever = true;
        config.bootstrapKeyIdHex = w::bytesToHex(w::Bytes(32, 'i'));
        config.bootstrapKeyHex = w::bytesToHex(w::Bytes(32, 'k'));
        for (unsigned channel : {1u, 2u}) {
            cli::PersistedPeerState peer;
            peer.valid = peer.confirmed = true;
            peer.peerId = "peer-" + std::to_string(channel);
            peer.peerHostName = "windows-" + std::to_string(channel);
            peer.peerAddress = "192.0.2." + std::to_string(channel);
            peer.localHostName = "linux";
            peer.peerChannel = channel;
            peer.settingsCounter = 100;
            persisted.peers.push_back(peer);
        }
        if (oneSaved) {
            unsaved = persisted.peers.back();
            persisted.peers.pop_back();
            if (removedSecond)
                persisted.removedPeers.push_back(*unsaved);
        }
        if (noSaved)
            persisted.peers.clear();
        persisted.preferredPeerId = "peer-1";
        persisted.preferredPeerChannel = 1;
        auto identity = w::ProtocolIdentity{w::hexToBytes("0102030405060708"), {}};
        const auto codec = w::ProtocolContext::create(identity).value();
        w::SettingsPacket settings{
            .localHostName = "linux",
            .localChannel = 0,
            .peerHostName = {},
            .counter = 100,
            .templateRows = {{false, 0, w::unsetSettingsKeyboardChannel(), "linux", 1},
                             {false, 1, 1, "windows-1", 1},
                             vacantThirdRow ? w::SettingsRow{false, 2, w::unsetSettingsKeyboardChannel(), "", 1}
                                            : w::SettingsRow{false, 2, 2, "windows-2", 1}},
        };
        history = codec.settingsBody(settings).value();
        cli::PeerDaemon::Services services{
            .save =
                [&](const auto& peers) {
                    if (!saves)
                        return false;
                    persisted = peers;
                    return true;
                },
            .connect =
                [&](const std::string&) {
                    ++dials;
                    return cli::PeerDaemon::Dial{};
                },
            .presence = [](const auto&) {},
            .switchDevice =
                [&](const std::string& id, auto, const auto&, auto, const auto& event, const auto&) {
                    if (event.toPeer)
                        hid.push_back(id);
                },
            .cancelSwitches = [](const auto&, auto) {},
            .setEnabled = {},
            .ownerChanged = {},
            .learnKeyboard = {},
            .settings = [&] { return history; },
            .saveSettings =
                [&](const auto& body) {
                    history = body;
                    return true;
                },
            .scan = {},
            .deviceCommand = {},
            .reloadDevices = {},
        };
        daemon = std::make_unique<cli::PeerDaemon>(config, persisted, std::move(services), output, errors, identity);
    }
    ~Harness() {
        remote.clear();
        daemon.reset();
    }
    cli::Bytes command(const cli::Args& tokens) { return std::get<cli::Bytes>(daemon->control(tokens)); }
    std::map<std::string, std::string> status() { return cli::parseControlFields(command({"status"})); }
    void add(unsigned index) {
        auto pair = sockets();
        const auto peer = index < persisted.peers.size() ? persisted.peers[index] : unsaved.value();
        require(daemon->accept(std::move(pair.first), peer.peerAddress, now), "coordinator rejected saved peer");
        remote.push_back(std::make_unique<Remote>(std::move(pair.second), peer, config, history, now));
    }
    void pump(unsigned rounds = 20) {
        for (unsigned turn = 0; turn < rounds; ++turn) {
            daemon->observeMouse(true);
            daemon->advance(now);
            for (auto& peer : remote)
                peer->pump(now);
            now.monotonic += 1ms;
        }
    }
    std::optional<cli::PersistedPeerState> unsaved;
};

void twoConcurrentPeersAndTargetedSwitch() {
    Harness h;
    h.add(0);
    h.add(1);
    h.pump();
    auto fields = h.status();
    require(fields["peerCount"] == "2" && fields["peer0.ready"] == "1" && fields["peer1.ready"] == "1",
            "both saved peers did not independently become ready");
    require(fields["peer0.paired"] == "1" && fields["peer1.paired"] == "1" && h.persisted.peers.size() == 2 &&
                h.persisted.preferredPeerId == "peer-1",
            "concurrent handshake lost pairing or changed preferred selection");
    require(h.command({"switch", "direction=1"}).starts_with("error ambiguous"),
            "destinationless two-peer switch silently chose a peer");
    require(h.command({"switch", "peer-id=peer-2", "connection=9999", "direction=1"}).starts_with("error stale"),
            "stale connection selected the current session");
    const auto bGeneration = fields["peer1.connection"];
    require(h.command({"clipboard", "peer-id=peer-2", "connection=" + bGeneration, "hex=7461726765746564"})
                .starts_with("ok"),
            "destination's preparatory clipboard upload was rejected");
    require(
        h.command({"switch", "peer-id=peer-2", "connection=" + bGeneration, "request-id=42", "direction=1", "pos=0.5"})
            .starts_with("ok"),
        "targeted B switch was rejected");
    require(h.hid.size() == 1 && h.hid.front() == "peer-2", "optimistic HID used another peer's mapping");
    h.remote[0]->inject(w::makeSetCurrentHostBody(1), w::DevicePacketProfile::SetCurrentHost);
    h.daemon->advance(h.now);
    require(h.command({"switch", "peer-id=peer-1", "connection=" + fields["peer0.connection"], "request-id=43",
                       "direction=0"})
                .starts_with("error another"),
            "wrong-peer acknowledgement completed B's pending switch");
    h.pump();
    fields = h.status();
    require(h.remote[0]->receivedSwitches == 0 && h.remote[1]->receivedSwitches == 1 &&
                fields["peer1.ackRequestId"] == "42" && fields["handoffPeerId"] == "peer-2",
            "switch destination/ACK or clipboard handoff identity was not pinned to B");
    require(h.remote[0]->clipboardOffers == 0 && h.remote[1]->clipboardOffers == 1,
            "handoff clipboard offer went to an unrelated peer");
    h.now.monotonic += 16s;
    h.now.unixSeconds += 16;
    h.pump();
    require(h.remote[0]->heartbeatEchoes > 0 && h.remote[1]->heartbeatEchoes > 0,
            "one active transport suppressed another transport's heartbeat");
}

void isolatedDisconnectAndControl() {
    Harness h;
    h.add(0);
    h.add(1);
    h.pump();
    h.remote[0]->stopped = true;
    h.remote[0]->writer.reset();
    h.remote[0]->socket.reset();
    h.daemon->advance(h.now);
    auto fields = h.status();
    require(fields["peer0.connected"] == "0" && fields["peer1.ready"] == "1" && h.persisted.peers.size() == 2,
            "disconnecting A cleared B's session or authorization");

    auto pair = sockets();
    cli::ControlInput controls;
    require(controls.addClient(std::move(pair.first)), "control client rejected");
    require(cli::writeAll(pair.second.get(), "status\n"), "control request write failed");
    controls.process(-1, [&](const std::string& request) { return h.daemon->control(cli::splitWhitespace(request)); });
    const auto response = readAvailable(pair.second.get());
    require(response.starts_with("ok") && response.find("peer1.ready=1") != std::string::npos,
            "control status could not run beside two peer transports");
    require(h.command({"unpair", "peer-id=missing"}).starts_with("error") && h.persisted.peers.size() == 2,
            "unknown remote removal deleted unrelated trust");
}

void nativeSelectiveRemoval() {
    for (const unsigned target : {0u, 1u}) {
        Harness h;
        h.add(0);
        h.add(1);
        h.pump();
        auto fields = h.status();
        const auto targetId = "peer-" + std::to_string(target + 1);
        const auto survivor = 1 - target;
        for (auto& remote : h.remote)
            remote->settingsReceived.clear();
        h.daemon->advance(h.now);
        const auto began = h.now.monotonic;
        auto response = h.daemon->control(
            {"unpair", "peer-id=" + targetId, "connection=" + fields["peer" + std::to_string(target) + ".connection"]});
        require(std::holds_alternative<cli::PendingControlReply>(response), "native removal did not use grace");
        auto pending = std::get<cli::PendingControlReply>(response);
        h.pump(2);
        require(!pending.poll(h.now.monotonic) && h.persisted.peers.size() == 2 && h.daemon->descriptors().size() == 2,
                "removal skipped 250ms grace");
        require(h.remote[0]->settingsReceived.size() == 1 && h.remote[1]->settingsReceived.size() == 1 &&
                    h.remote[0]->settingsReceived.back() == h.remote[1]->settingsReceived.back(),
                "removal did not disseminate identical Settings plaintext to both remotes");
        const auto codec = w::ProtocolContext::create(h.remote[0]->config.identity).value();
        const auto sent = codec.settings(h.remote[0]->settingsReceived.back()).value();
        require(sent.rows[0].hostName == "linux" && sent.rows[target + 1].hostName == "--remove-from-flow" &&
                    sent.rows[survivor + 1].hostName == "windows-" + std::to_string(survivor + 1),
                "selective removal marked local/survivor host or lost target identity");
        h.remote[target]->stopped = true;
        h.now.monotonic = began + 249ms;
        h.daemon->advance(h.now);
        require(!pending.poll(h.now.monotonic), "removal completed before native grace");
        h.now.monotonic += 1ms;
        h.daemon->advance(h.now);
        const auto completed = pending.poll(h.now.monotonic);
        require(completed && completed->starts_with("ok") &&
                    completed->find("remoteConfirmed=0") != std::string::npos && h.persisted.peers.size() == 1 &&
                    h.persisted.removedPeers.size() == 1 && h.persisted.removedPeers[0].peerId == targetId &&
                    h.persisted.peers[0].peerId != targetId && h.daemon->descriptors().size() == 1,
                "removal did not durably revoke exactly the target after grace");
        require(h.status()["peer0.ready"] == "1", "removal interrupted the survivor's ready session");
        const auto retained = codec.settings(w::parseFarsPacketResult(h.history).value().payload).value();
        require(retained.rows[target + 1].hostName.empty() &&
                    retained.rows[survivor + 1].hostName == sent.rows[survivor + 1].hostName &&
                    retained.counter == sent.counter,
                "removal persistence lost survivor or changed revision");
        auto duplicate = sockets();
        require(!h.daemon->accept(std::move(duplicate.first), "192.0.2." + std::to_string(target + 1), h.now),
                "late inbound connection resurrected a tombstoned peer");
    }
}

void incomingRemovalScopeAndFailure() {
    for (const bool own : {false, true}) {
        Harness h;
        h.add(0);
        h.add(1);
        h.pump();
        const auto codec = w::ProtocolContext::create(h.remote[0]->config.identity).value();
        auto table = codec.settings(w::parseFarsPacketResult(h.history).value().payload).value();
        table.senderChannel = 1;
        ++table.counter;
        table.rows[own ? 0 : 2].hostName = "--remove-from-flow";
        h.remote[0]->inject(codec.settingsTableBody(table).value(), w::DevicePacketProfile::Settings);
        const auto began = h.now.monotonic;
        h.daemon->advance(h.now);
        require(h.persisted.peers.size() == 2, "incoming removal bypassed grace");
        h.now.monotonic = began + 250ms;
        h.daemon->advance(h.now);
        require(h.persisted.peers.size() == (own ? 0 : 1) && h.persisted.removedPeers.size() == (own ? 2 : 1),
                "incoming own/remote marker revoked the wrong authorization scope");
        if (!own)
            require(h.persisted.peers[0].peerId == "peer-1" && h.status()["peer0.ready"] == "1",
                    "third-host removal forgot its authenticated sender");
    }
    Harness failed;
    require(failed.command({"unpair", "peer-id=peer-2"}).starts_with("error no established") &&
                failed.persisted.peers.size() == 2,
            "no-transport removal silently fell back to local forget");
    failed.add(0);
    failed.pump();
    failed.daemon->advance(failed.now);
    auto pendingReply = failed.daemon->control({"unpair", "peer-id=peer-2"});
    require(std::holds_alternative<cli::PendingControlReply>(pendingReply), "offline native removal rejected");
    failed.saves = false;
    failed.now.monotonic += 250ms;
    failed.daemon->advance(failed.now);
    const auto result = std::get<cli::PendingControlReply>(pendingReply).poll(failed.now.monotonic);
    require(result && result->starts_with("error") && failed.persisted.peers.size() == 2 &&
                failed.status()["settingsConflict"] == "1",
            "primary-save failure falsely reported successful durable removal");
}

void independentReconnectAndPersistenceFailure() {
    Harness reconnect(true);
    reconnect.daemon->advance(reconnect.now);
    require(reconnect.dials == 2, "startup only attempted the preferred saved peer");
    reconnect.daemon->advance(reconnect.now);
    require(reconnect.dials == 2, "reconnect debounce was ignored");
    reconnect.now.monotonic += 5s;
    reconnect.daemon->advance(reconnect.now);
    require(reconnect.dials == 4, "one peer's retry gate starved the other peer");

    Harness offline;
    offline.saves = false;
    require(
        offline.command({"peer-disable", "peer-id=peer-2"}).starts_with("error") && offline.persisted.peers[1].enabled,
        "failed exact-peer save modified persisted flags");
    offline.saves = true;
    require(offline.command({"peer-disable", "peer-id=peer-2"}).starts_with("ok") &&
                offline.persisted.peers[0].enabled && !offline.persisted.peers[1].enabled,
            "disabling B modified A's configuration");
    require(offline.command({"advertise", "add", "peer=192.0.2.3", "ms=30000"}).starts_with("error") &&
                offline.persisted.peers.size() == 2,
            "third peer attempt erased existing records");
}

void additivePairingKeepsFirstPeer() {
    Harness h(false, true);
    h.add(0);
    h.pump();
    require(h.daemon->discovered("192.0.2.2", 2, "windows-2", true, true) &&
                !h.daemon->discovered("192.0.2.2", 2, "windows-2", true),
            "one-peer daemon did not answer explicit discovery independently of pairing");
    auto unsolicited = sockets();
    require(!h.daemon->accept(std::move(unsolicited.first), "192.0.2.3", h.now),
            "discovery opened an unauthorized pairing window");
    const auto generation = h.status()["peer0.connection"];
    const auto reply = h.command({"advertise", "add", "peer=192.0.2.2", "ms=30000"});
    const auto fields = cli::parseControlFields(reply);
    require(reply.starts_with("ok") && fields.contains("peer-id") && !fields.at("peer-id").empty() &&
                h.persisted.peers.size() == 1,
            "additive pairing failed to reserve an independent candidate");
    auto other = sockets();
    require(!h.daemon->accept(std::move(other.first), "192.0.2.3", h.now), "pairing admitted another endpoint");
    auto failedFirstTransport = sockets();
    require(h.daemon->accept(std::move(failedFirstTransport.first), "192.0.2.2", h.now),
            "candidate's first transport was not admitted");
    failedFirstTransport.second.reset();
    h.pump(2);
    const auto afterFailure = h.status();
    require(afterFailure.at("pairing") == "1" && afterFailure.at("pairingPeerId") == fields.at("peer-id") &&
                h.persisted.peers.size() == 1,
            "early disconnect ended the pairing window or changed existing trust");
    h.add(1);
    h.pump();
    const auto indexed = h.status();
    const auto prefix = indexed.at("peer0.id") == "peer-1" ? std::string("peer0.") : std::string("peer1.");
    require(h.persisted.peers.size() == 2 && h.persisted.peers[0].peerId == "peer-1" &&
                h.persisted.peers[1].peerId == fields.at("peer-id") && h.persisted.peers[1].confirmed &&
                indexed.at(prefix + "connection") == generation && indexed.at(prefix + "ready") == "1",
            "additive pairing lost or replaced the established session");
}

void silentPeerExpiresWithoutDroppingSurvivor() {
    Harness h;
    h.add(0);
    h.add(1);
    h.pump();
    const auto fields = h.status();
    require(fields.at("peer0.ready") == "1" && fields.at("peer1.ready") == "1", "test peers not ready");
    const auto b = fields.at("peer1.connection");
    h.now.monotonic += 59s;
    h.now.unixSeconds += 59;
    h.daemon->advance(h.now);
    require(h.status().at("peer0.ready") == "1", "silent peer expired before deadline");

    auto& remote = *h.remote[1];
    const auto heartbeat =
        w::makeHeartbeatFrame(100, h.now.unixSeconds, remote.session->sessionKeyId(), remote.session->sessionKey());
    require(remote.writer->queueFrame(heartbeat) && remote.writer->flush(), "could not send B heartbeat");
    h.now.monotonic += 2s;
    h.now.unixSeconds += 2;
    h.daemon->advance(h.now);
    const auto after = h.status();
    require(after.at("peer0.connected") == "0" && after.at("peer0.paired") == "1" && after.at("peer1.ready") == "1" &&
                after.at("peer1.connection") == b && h.persisted.peers.size() == 2 && h.persisted.removedPeers.empty(),
            "idle timeout left a stale peer ready, revoked pairing, or interrupted the other peer");
}

void survivorCanReconnectWhenItStillKnowsRemovedHost() {
    Harness h(false, true, true);
    h.add(0);
    h.pump();
    require(h.status().at("peer0.ready") == "1" && h.persisted.peers.size() == 1 &&
                h.persisted.removedPeers.size() == 1 && h.persisted.removedPeers[0].peerId == "peer-2",
            "third-party topology prevented reconnect or resurrected a removed pairing");
    auto socket = sockets();
    require(!h.daemon->accept(std::move(socket.first), "192.0.2.2", h.now),
            "third-party topology re-authorized inbound from the removed host");
}

void horizontalPlacementSync() {
    Harness h(false, true, true);
    h.add(0);
    h.pump();
    const auto status = h.status();
    require(status.at("peer0.horizontalSide") == "right", "initial horizontal layout missing");
    const auto codec = w::ProtocolContext::create(h.remote[0]->config.identity).value();
    auto table = codec.settings(w::parseFarsPacketResult(h.history).value().payload).value();
    table.senderChannel = 1;
    ++table.counter;
    std::swap(table.rows[0], table.rows[1]);
    std::swap(table.rows[1], table.rows[2]);
    h.remote[0]->inject(codec.settingsTableBody(table).value(), w::DevicePacketProfile::Settings);
    h.pump();
    require(h.status().at("peer0.horizontalSide") == "left", "remote row order did not update placement");
    require(h.command({"peer-place", "peer-id=peer-1", "connection=" + status.at("peer0.connection"), "side=right"})
                .starts_with("ok "),
            "local placement edit failed");
    h.pump();
    const auto sent = codec.settings(w::parseFarsPacketResult(h.history).value().payload).value();
    require(sent.counter == table.counter + 1 && sent.senderChannel == 0 && sent.rows[0].channel == 0 &&
                sent.rows[2].channel == 1 && sent.rows[1].hostName == "windows-2" &&
                sent.rows[1].keyboardChannel == 2 && h.persisted.peers.size() == 1 &&
                h.persisted.removedPeers.size() == 1,
            "placement edit changed channel mappings, third row, or pairing");
    require(h.remote[0]->session->horizontalPeerOnRight() == false, "local row order did not reach remote session");
}

void sharedTwoPeerPlacement() {
    Harness h;
    h.add(0);
    h.add(1);
    h.pump();
    require(!h.status().contains("peer0.horizontalSide"), "same-side peers claimed the same edge");
    const auto codec = w::ProtocolContext::create(h.remote[0]->config.identity).value();
    auto table = codec.settings(w::parseFarsPacketResult(h.history).value().payload).value();
    ++table.counter;
    std::swap(table.rows[0], table.rows[2]);
    std::swap(table.rows[1], table.rows[2]);
    for (unsigned index = 0; index < 2; ++index) {
        table.senderChannel = index + 1;
        h.remote[index]->inject(codec.settingsTableBody(table).value(), w::DevicePacketProfile::Settings);
    }
    h.pump();
    auto status = h.status();
    require(status.at("peer0.horizontalSide") == "right" && status.at("peer1.horizontalSide") == "left",
            "opposite-side Windows placements did not reach Linux status");

    require(h.command({"peer-place", "peer-id=peer-1", "connection=" + status.at("peer0.connection"), "side=left"})
                .starts_with("ok "),
            "two-peer horizontal placement edit failed");
    h.pump();
    status = h.status();
    require(status.at("peer0.horizontalSide") == "left" && status.at("peer1.horizontalSide") == "right",
            "two-peer placement edit did not swap Linux status sides");
    require(
        h.remote[0]->session->horizontalPeerOnRight() == true && h.remote[1]->session->horizontalPeerOnRight() == false,
        "two-peer placement edit did not reach both remote sessions");

    require(h.command({"peer-place", "peer-id=peer-1", "connection=" + status.at("peer0.connection"), "side=right"})
                .starts_with("ok "),
            "two-peer horizontal placement revert failed");
    h.pump();
    status = h.status();
    require(status.at("peer0.horizontalSide") == "right" && status.at("peer1.horizontalSide") == "left",
            "two-peer placement revert did not update Linux status sides");
    require(
        h.remote[0]->session->horizontalPeerOnRight() == false && h.remote[1]->session->horizontalPeerOnRight() == true,
        "two-peer placement revert did not reach both remote sessions");
}

void twoSavedPeersOneOfflineHorizontalPlacement() {
    Harness h;
    h.add(0);
    h.pump();
    auto status = h.status();
    require(status.at("peerCount") == "2" && status.at("peer0.ready") == "1" && status.at("peer1.ready") == "0",
            "expected one ready and one offline saved peer");
    require(status.at("peer0.horizontalSide") == "right" && !status.contains("peer1.horizontalSide"),
            "online peer horizontal side was hidden when second peer was offline");
    require(h.command({"peer-place", "peer-id=peer-1", "connection=" + status.at("peer0.connection"), "side=left"})
                .starts_with("ok "),
            "placement edit failed when second saved peer was offline");
    h.pump();
    status = h.status();
    require(status.at("peer0.horizontalSide") == "left", "online peer status did not reflect left placement");
    require(h.remote[0]->session->horizontalPeerOnRight() == true,
            "remote session did not receive local-on-right row order");
}

void staleOfflinePeerAlreadyAbsentFromTopologyCanBeRemoved() {
    Harness h(false, false, false, false, true);
    h.add(0);
    h.pump();

    const auto reply = h.command({"unpair", "peer-id=peer-2"});
    require(reply.starts_with("ok peer removed") && h.persisted.peers.size() == 1 &&
                h.persisted.peers[0].peerId == "peer-1" && h.persisted.removedPeers.size() == 1 &&
                h.persisted.removedPeers[0].peerId == "peer-2",
            "offline peer absent from device Settings could not be removed");
    h.daemon->advance(h.now);
    require(h.status().at("peerCount") == "1" && h.status().at("peer0.ready") == "1",
            "removing stale offline peer disrupted active survivor");
}
}

int main() {
    try {
        {
            Harness h(false, false, false, true);
            require(h.daemon->discovered("192.0.2.1", 1, "windows-1", true, true),
                    "empty daemon did not answer an explicit search");
            auto unsolicited = sockets();
            require(!h.daemon->accept(std::move(unsolicited.first), "192.0.2.2", h.now),
                    "discovery admitted an unrelated address");
            h.command({"service-disable"});
            require(!h.daemon->discovered("192.0.2.1", 1, "windows-1", true, true),
                    "disabled Flow answered an explicit search");
            h.command({"service-enable"});
            require(h.daemon->discovered("192.0.2.1", 1, "windows-1", true, true),
                    "re-enabled Flow did not answer an explicit search");
            auto requester = sockets();
            require(h.daemon->accept(std::move(requester.first), "192.0.2.1", h.now),
                    "discovery requester could not begin pairing directly");
        }
        twoConcurrentPeersAndTargetedSwitch();
        isolatedDisconnectAndControl();
        independentReconnectAndPersistenceFailure();
        additivePairingKeepsFirstPeer();
        silentPeerExpiresWithoutDroppingSurvivor();
        survivorCanReconnectWhenItStillKnowsRemovedHost();
        horizontalPlacementSync();
        sharedTwoPeerPlacement();
        twoSavedPeersOneOfflineHorizontalPlacement();
        staleOfflinePeerAlreadyAbsentFromTopologyCanBeRemoved();
        nativeSelectiveRemoval();
        incomingRemovalScopeAndFailure();
        std::cout << "two-peer coordinator tests passed\n";
    } catch (const std::exception& exception) {
        std::cerr << "two-peer coordinator test failed: " << exception.what() << '\n';
        return 1;
    }
}
