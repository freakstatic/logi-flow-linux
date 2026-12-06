#include "logi/flow/lib/session/ClipboardSession.hpp"
#include "logi/flow/lib/session/FlowSession.hpp"
#include "logi/flow/lib/session/GroupCoordinator.hpp"
#include "logi/flow/lib/session/GroupSettings.hpp"

#include <array>
#include <deque>
#include <iostream>
#include <stdexcept>

namespace wire = logi::flow::lib;
namespace flow = logi::flow::session;

struct Peer {
    std::string host;
    flow::PeerState saved;
    std::deque<wire::Bytes> output;
    flow::ClipboardState clipboard;
    flow::FlowSession protocol;
    unsigned switches = 0;

    static flow::SessionConfig configuration(const std::string& host, bool initiator, const std::string& remote,
                                             std::uint32_t slot) {
        flow::SessionConfig config;
        config.localHostName = host;
        config.localChannel = initiator ? slot : 0;
        config.localKeyboardChannel = config.localChannel;
        config.remoteAddress = initiator ? "192.0.2.1" : "192.0.2." + std::to_string(slot + 1);
        config.mode = initiator ? flow::SessionMode::SavedReconnect : flow::SessionMode::Inbound;
        config.identity.device = wire::hexToBytes("0102030405060708");
        config.bootstrapId = wire::hexToBytes(wire::kBootstrapKeyIdHex);
        config.bootstrapKey = wire::hexToBytes(wire::kBootstrapKeyHex);
        config.peer.valid = config.peer.confirmed = true;
        config.peer.peerHostName = remote;
        config.peer.peerId = remote;
        config.peer.peerAddress = config.remoteAddress;
        config.peer.localHostName = host;
        config.peer.localChannel = config.localChannel;
        config.peer.peerChannel = initiator ? 0 : slot;

        const wire::SettingsPacket settings{
            .localHostName = host,
            .localChannel = config.localChannel,
            .localKeyboardChannel = config.localKeyboardChannel,
            .peerHostName = config.peer.peerHostName,
            .peerChannel = config.peer.peerChannel,
            .peerKeyboardChannel = config.peer.peerChannel,
            .counter = 1,
            .templateRows = {},
        };
        config.localSettingsBody =
            wire::ProtocolContext::create(config.identity).value().settingsBody(settings).value();
        return config;
    }

    explicit Peer(flow::SessionConfig config)
        : host(config.localHostName),
          saved(config.peer),
          protocol(std::move(config), [&](const flow::SessionAction& action) {
              if (const auto* frame = std::get_if<flow::SendFrame>(&action))
                  output.push_back(frame->bytes);
              else if (const auto* peer = std::get_if<flow::PersistPeer>(&action))
                  saved = peer->peer;
              else if (std::holds_alternative<flow::ForgetPeer>(action))
                  saved = {};
              else if (std::holds_alternative<flow::SwitchDevice>(action))
                  ++switches;
              else if (const auto* packet = std::get_if<flow::ClipboardPacket>(&action)) {
                  flow::ClipboardServices services;
                  services.send = [&](const wire::Bytes& frame) {
                      output.push_back(frame);
                      return true;
                  };
                  static_cast<void>(flow::handleClipboardPacket(protocol.sessionKeyId(), protocol.sessionKey(), host,
                                                                clipboard, services, packet->packet.klass,
                                                                packet->packet.payload, std::cerr));
              }
              return true;
          }) {}

    Peer(std::string name, bool initiator, const std::string& remote, std::uint32_t slot)
        : Peer(configuration(name, initiator, remote, slot)) {}
};

void accepted(const logi::core::Result<bool>& result) {
    if (!result || !result.value())
        throw std::runtime_error(result ? "session rejected operation" : result.error().message());
}

void accepted(const logi::core::Result<flow::SessionProgress>& result) {
    if (!result || result.value() != flow::SessionProgress::Connected)
        throw std::runtime_error(result ? "session closed" : result.error().message());
}
void accepted(const logi::core::Result<flow::SwitchSubmission>& result) {
    if (!result || result.value() == flow::SwitchSubmission::TransportRejected)
        throw std::runtime_error(result ? "switch frames rejected" : result.error().message());
}

void exchange(Peer& first, Peer& second) {
    for (unsigned round = 0; round < 100; ++round) {
        if (first.output.empty() && second.output.empty())
            return;
        for (auto pair : {std::pair{&first, &second}, std::pair{&second, &first}}) {
            while (!pair.first->output.empty()) {
                auto bytes = std::move(pair.first->output.front());
                pair.first->output.pop_front();
                const auto received = pair.second->protocol.processInput(bytes, flow::SessionTime::now());
                if (!received || !pair.second->protocol.snapshot().removed)
                    accepted(received);
            }
        }
    }
    throw std::runtime_error("unbounded packet exchange");
}

void connectSavedPair(Peer& server, Peer& client) {
    accepted(server.protocol.begin(flow::SessionTime::now()));
    accepted(client.protocol.begin(flow::SessionTime::now()));
    exchange(client, server);
    accepted(client.protocol.refreshSettings());
    exchange(client, server);
    server.protocol.observeMouse(0);
    accepted(server.protocol.advance(flow::SessionTime::now(), flow::TickMode::TransportBusy));
    exchange(server, client);
    if (!client.protocol.snapshot().readiness.ready() || !server.protocol.snapshot().readiness.ready())
        throw std::runtime_error(
            "peers did not become ready: client=" + client.protocol.snapshot().readiness.describe(true, client.saved) +
            " server=" + server.protocol.snapshot().readiness.describe(true, server.saved) +
            " finalized=" + std::to_string(server.protocol.snapshot().readiness.settingsFinalized()));
}

int main() {
    try {
        Peer server("server", false, "client", 1);
        Peer client("client", true, "server", 1);
        Peer secondServer("server", false, "second", 2);
        Peer secondClient("second", true, "server", 2);
        connectSavedPair(server, client);
        connectSavedPair(secondServer, secondClient);
        flow::GroupCoordinator group;
        group.handoff.begin(server.saved.peerId, 1, 1, flow::Clock::now());
        if (group.handoff.allowsIncoming(secondServer.saved.peerId, true))
            throw std::runtime_error("competing peer bypassed the pinned handoff");
        accepted(client.protocol.submitSwitch({}, flow::SessionTime::now()));
        exchange(client, server);
        if (server.switches != 1 || client.switches != 2)
            throw std::runtime_error("host switching lost departure or local-return actions");
        accepted(server.protocol.submitSwitch({}, flow::SessionTime::now()));
        exchange(server, client);
        if (server.switches != 3 || client.switches != 3)
            throw std::runtime_error("reverse handoff lost departure or local-return actions");

        client.clipboard.rememberLocal("client-example", "text/plain", "hello");
        client.output.push_back(wire::makeClipboardUpdateFrame(client.host, "client-example", {"text/plain"},
                                                               client.protocol.sessionKeyId(),
                                                               client.protocol.sessionKey()));
        exchange(client, server);
        if (!server.clipboard.remotePending || server.clipboard.remoteData != "hello")
            throw std::runtime_error("clipboard transfer failed");
        if (secondServer.switches != 0 || secondServer.clipboard.remotePending)
            throw std::runtime_error("traffic leaked to the second tunnel");

        secondClient.protocol.close();
        secondServer.protocol.close();
        if (group.disconnectedAction({.savedReconnectEnabled = true}, false, flow::Clock::now()) !=
            flow::DisconnectedPeerAction::Dial)
            throw std::runtime_error("saved reconnect did not get scheduled");
        auto serverConfig =
            Peer::configuration(server.host, false, secondServer.saved.peerHostName, secondServer.saved.peerChannel);
        auto clientConfig = Peer::configuration(secondClient.host, true, secondClient.saved.peerHostName,
                                                secondClient.saved.localChannel);
        serverConfig.peer = secondServer.saved;
        clientConfig.peer = secondClient.saved;
        Peer reconnectedServer(std::move(serverConfig));
        Peer reconnectedClient(std::move(clientConfig));
        connectSavedPair(reconnectedServer, reconnectedClient);
        if (!server.protocol.snapshot().readiness.ready())
            throw std::runtime_error("the first tunnel was interrupted by reconnect");

        const auto config = Peer::configuration(server.host, false, client.host, 1);
        const auto codec = wire::ProtocolContext::create(config.identity).value();
        auto table = server.protocol.horizontalSettingsSnapshot().value();
        for (auto& row : table.rows) {
            if (row.channel == reconnectedServer.saved.peerChannel) {
                row.hostName = reconnectedServer.saved.peerHostName;
                row.keyboardChannel = row.channel;
                row.enabled = 1;
            }
        }
        table.counter = std::max(server.protocol.snapshot().lastSettingsCounter,
                                 reconnectedServer.protocol.snapshot().lastSettingsCounter);
        table.senderChannel = config.localChannel;
        const auto removal =
            codec
                .hostRemovalBodies(table, server.host, config.localChannel, reconnectedServer.saved.peerHostName,
                                   reconnectedServer.saved.peerChannel)
                .value();
        const std::array recipients{&server.protocol, &reconnectedServer.protocol};
        const auto sent = flow::broadcastGroupSettings(recipients, removal.broadcastBody);
        if (sent.failure || sent.queued != recipients.size())
            throw std::runtime_error("removal broadcast failed");
        exchange(server, client);
        exchange(reconnectedServer, reconnectedClient);
        const auto now = flow::Clock::now();
        auto transaction = flow::GroupRemoval::begin({reconnectedServer.saved.peerId}, removal.localBody, now);
        flow::PeerGroupState saved{{server.saved, reconnectedServer.saved}, {}, {}, {}};
        auto next = transaction.prepareCommit(config.identity, saved, now + flow::kGroupRemovalGrace);
        if (!next || next->peers.size() != 1 || next->peers.front().peerId != server.saved.peerId ||
            !reconnectedClient.protocol.snapshot().removed || !client.protocol.snapshot().readiness.ready())
            throw std::runtime_error("selective removal did not preserve the first tunnel");
        reconnectedServer.protocol.close();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
