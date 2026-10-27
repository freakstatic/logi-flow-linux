#include "logi/flow/lib/session/FlowSession.hpp"
#include "logi/flow/lib/session/ClipboardSession.hpp"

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

    static flow::SessionConfig configuration(const std::string& host, bool initiator) {
        flow::SessionConfig config;
        config.localHostName = host;
        config.localChannel = initiator ? 1 : 0;
        config.localKeyboardChannel = config.localChannel;
        config.remoteAddress = initiator ? "192.0.2.2" : "192.0.2.1";
        config.mode = initiator ? flow::SessionMode::SavedReconnect : flow::SessionMode::Inbound;
        config.identity.device = wire::hexToBytes("0102030405060708");
        config.bootstrapId = wire::hexToBytes(wire::kBootstrapKeyIdHex);
        config.bootstrapKey = wire::hexToBytes(wire::kBootstrapKeyHex);
        config.peer.valid = config.peer.confirmed = true;
        config.peer.peerHostName = initiator ? "server" : "client";
        config.peer.peerAddress = config.remoteAddress;
        config.peer.localHostName = host;
        config.peer.localChannel = config.localChannel;
        config.peer.peerChannel = initiator ? 0 : 1;
        return config;
    }

    Peer(std::string name, bool initiator)
        : host(std::move(name)), protocol(configuration(host, initiator), [&](const flow::SessionAction& action) {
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
                services.send = [&](const wire::Bytes& frame) { output.push_back(frame); return true; };
                static_cast<void>(flow::handleClipboardPacket(protocol.sessionKeyId(), protocol.sessionKey(),
                    host, clipboard, services, packet->packet.klass, packet->packet.payload, std::cerr));
            }
            return true;
        }) {}
};

void accepted(const logi::core::Result<bool>& result) {
    if (!result || !result.value())
        throw std::runtime_error(result ? "session rejected operation" : result.error().message());
}

void exchange(Peer& first, Peer& second) {
    for (unsigned round = 0; round < 100; ++round) {
        if (first.output.empty() && second.output.empty())
            return;
        for (auto pair : {std::pair{&first, &second}, std::pair{&second, &first}}) {
            while (!pair.first->output.empty()) {
                auto bytes = std::move(pair.first->output.front());
                pair.first->output.pop_front();
                accepted(pair.second->protocol.receive(bytes, flow::SessionTime::now()));
            }
        }
    }
    throw std::runtime_error("unbounded packet exchange");
}

int main() {
    try {
        Peer server("server", false);
        Peer client("client", true);
        accepted(server.protocol.start(flow::SessionTime::now()));
        accepted(client.protocol.start(flow::SessionTime::now()));
        exchange(client, server);
        accepted(client.protocol.refreshSettings());
        exchange(client, server);
        server.protocol.observeMouse(0);
        accepted(server.protocol.tick(flow::SessionTime::now(), flow::TickMode::TransportBusy));
        exchange(server, client);
        if (!client.protocol.snapshot().readiness.ready() || !server.protocol.snapshot().readiness.ready())
            throw std::runtime_error("peers did not become ready: client=" +
                client.protocol.snapshot().readiness.describe(true, client.saved) + " server=" +
                server.protocol.snapshot().readiness.describe(true, server.saved) + " finalized=" +
                std::to_string(server.protocol.snapshot().readiness.settingsFinalized()));
        accepted(client.protocol.requestSwitch({}, flow::SessionTime::now()));
        exchange(client, server);
        if (server.switches != 1 || client.switches != 2)
            throw std::runtime_error("host switching lost departure or local-return actions");
        accepted(server.protocol.requestSwitch({}, flow::SessionTime::now()));
        exchange(server, client);
        if (server.switches != 3 || client.switches != 3)
            throw std::runtime_error("reverse handoff lost departure or local-return actions");

        client.clipboard.rememberLocal("client-example", "text/plain", "hello");
        client.output.push_back(wire::makeClipboardUpdateFrame(client.host, "client-example", {"text/plain"},
            client.protocol.sessionKeyId(), client.protocol.sessionKey()));
        exchange(client, server);
        if (!server.clipboard.remotePending || server.clipboard.remoteData != "hello")
            throw std::runtime_error("clipboard transfer failed");
        client.protocol.close();
        server.protocol.close();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
