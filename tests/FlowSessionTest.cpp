#include "logi/flow/lib/protocol/PlaintextPacket.hpp"
#include "logi/flow/lib/session/ClipboardSession.hpp"
#include "logi/flow/lib/session/FlowSession.hpp"

#include <algorithm>
#include <future>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace s = logi::flow::session;
namespace w = logi::flow::lib;
using w::Bytes;
using namespace std::chrono_literals;

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

template <class T>
void accepted(const logi::core::Result<T>& result) {
    require(result && result.value(), "session operation failed");
}

struct Harness {
    s::SessionTime now{s::Clock::time_point(10s), 100};
    std::vector<s::SessionAction> actions;
    bool writes = true;
    bool saves = true;
    bool throwOnWrite = false;
    std::function<void()> onWrite;
    s::SessionConfig config;
    s::FlowSession session;
    w::ProtocolContext codec;

    static s::SessionConfig configuration(s::SessionMode mode) {
        s::SessionConfig value;
        value.mode = mode;
        value.localHostName = "linux";
        value.remoteAddress = "192.0.2.1";
        value.identity.device = w::hexToBytes("0102030405060708");
        value.bootstrapId = Bytes(32, 'i');
        value.bootstrapKey = Bytes(32, 'k');
        value.peer.valid = value.peer.confirmed = mode == s::SessionMode::SavedReconnect;
        value.peer.peerAddress = value.remoteAddress;
        value.peer.peerHostName = "windows";
        value.peer.peerChannel = 1;
        return value;
    }
    explicit Harness(s::SessionMode mode = s::SessionMode::Inbound) : Harness(configuration(mode)) {}
    explicit Harness(s::SessionConfig value)
        : config(std::move(value)),
          session(config,
                  [&](const s::SessionAction& action) {
                      actions.push_back(action);
                      if (std::holds_alternative<s::SendFrame>(action)) {
                          if (onWrite)
                              onWrite();
                          if (throwOnWrite)
                              throw std::runtime_error("sink failure");
                          return writes;
                      }
                      return !std::holds_alternative<s::PersistPeer>(action) || saves;
                  }),
          codec(w::ProtocolContext::create(config.identity).value()) {}

    template <class T>
    std::size_t count() const {
        return std::count_if(actions.begin(), actions.end(),
                             [](const auto& action) { return std::holds_alternative<T>(action); });
    }
    void boot(bool fragmented = false) {
        accepted(session.start(now));
        if (config.mode == s::SessionMode::Inbound) {
            auto hello = w::makePeerClientHelloMaterial("windows");
            const auto frame = w::makeClientHelloFrame(hello.clientHelloBody, config.bootstrapId, config.bootstrapKey);
            if (fragmented) {
                for (char byte : frame)
                    accepted(session.receive(w::ByteView(&byte, 1), now));
            } else {
                accepted(session.receive(frame, now));
            }
        } else {
            const auto firstFrame = std::find_if(actions.begin(), actions.end(), [](const auto& action) {
                return std::holds_alternative<s::SendFrame>(action);
            });
            require(firstFrame != actions.end(), "outbound ClientHello was not emitted");
            const auto& sent = std::get<s::SendFrame>(*firstFrame);
            w::Frame frame;
            Bytes plaintext;
            require(
                w::parseMarconiFrame(sent.bytes, &frame) && w::decryptAesGcm(frame, config.bootstrapKey, &plaintext),
                "cannot decode ClientHello");
            auto server = w::makePeerServerHelloMaterial(w::parsePlaintextFarsPacket(plaintext).body, "windows");
            accepted(session.receive(
                w::makeServerHelloFrame(server.serverHelloBody, config.bootstrapId, config.bootstrapKey), now));
        }
        require(session.snapshot().active && session.sessionKey().size() == 32, "bootstrap did not activate session");
    }
    Bytes device(const Bytes& body, w::DevicePacketProfile profile = w::DevicePacketProfile::Settings) {
        auto frame = codec.deviceFrame(body, 1, profile, config.bootstrapId, config.bootstrapKey,
                                       session.sessionKeyId(), session.sessionKey());
        require(static_cast<bool>(frame), "cannot build test frame");
        return frame.value();
    }
    void connect() {
        const auto body = codec.deviceConnectBody(config.mode != s::SessionMode::Inbound, "windows", 1);
        accepted(session.receive(device(body.value(), w::DevicePacketProfile::Connect), now));
    }
    void settings() {
        w::SettingsPacket value{
            "windows", 1, w::unsetSettingsKeyboardChannel(), "linux", 0, w::unsetSettingsKeyboardChannel(), 5, true,
            true,      {}};
        accepted(session.receive(device(codec.settingsBody(value).value()), now));
    }
    void owner() {
        accepted(
            session.receive(w::makeGlobalSetOwnerFrame("windows", session.sessionKeyId(), session.sessionKey()), now));
    }
};

Bytes retainedSettings(const Harness& h) {
    const auto found = std::find_if(h.actions.rbegin(), h.actions.rend(), [](const auto& action) {
        return std::holds_alternative<s::LocalSettingsUpdated>(action);
    });
    require(found != h.actions.rend(), "device Settings snapshot was not reported");
    return std::get<s::LocalSettingsUpdated>(*found).body;
}

w::DecodedSettings decodeSettings(const Harness& h, const Bytes& body) {
    return h.codec.settings(w::parseFarsPacketResult(body).value().payload).value();
}

w::DecodedSettings sentSettings(const Harness& h) {
    for (auto it = h.actions.rbegin(); it != h.actions.rend(); ++it) {
        const auto* sent = std::get_if<s::SendFrame>(&*it);
        if (!sent || sent->kind != s::SendFrame::Kind::Settings)
            continue;
        w::Frame frame;
        Bytes plaintext;
        require(
            w::parseMarconiFrame(sent->bytes, &frame) && w::decryptAesGcm(frame, h.session.sessionKey(), &plaintext),
            "cannot decode sent Settings frame");
        const auto outer = w::parsePlaintextFarsPacket(plaintext);
        const auto packet = h.codec.devicePacket(outer.payload(), h.config.bootstrapId, h.config.bootstrapKey).value();
        return h.codec.settings(packet.payload).value();
    }
    throw std::runtime_error("no sent Settings frame");
}

void ownershipContinuity() {
    auto config = Harness::configuration(s::SessionMode::Inbound);
    config.initialOwnership.observeRemote({"", 0, "windows", 1});
    s::FlowSession session(config, [](const s::SessionAction&) { return true; });
    accepted(session.start(s::SessionTime::now()));
    require(session.ownership().known() && session.ownership().host() == "windows", "prior owner lost on reconnect");
    require(!session.ownership().localMouse(), "stale mouse observation imported on reconnect");
}

void clipboardClockAndCorrelation() {
    s::ClipboardState state;
    s::ClipboardServices services;
    auto now = s::Clock::time_point(10s);
    bool writes = true;
    unsigned sent = 0, canceled = 0, failed = 0;
    services.now = [&] { return now; };
    services.send = [&](const Bytes&) {
        ++sent;
        return writes;
    };
    services.cancelWork = [&] { ++canceled; };
    services.outputFailed = [&] { ++failed; };
    std::ostringstream errors;
    const Bytes id(32, 'i'), key(32, 'k');
    const auto update = w::parseFarsPacketResult(w::makeClipboardUpdateBody("remote", "clip", {"text/plain"})).value();
    require(s::handleClipboardPacket(id, key, "local", state, services, update.klass, update.payload, errors),
            "library clipboard update unrecognized");
    require(state.requestActive && sent == 1 && state.requestDeadline == now + 300s,
            "injected clipboard deadline ignored");
    const auto stale = state.lastRequestedRemoteRequestId;
    now += 300s;
    require(s::serviceClipboardSession(id, key, "local", state, services, errors), "clipboard retry failed");
    require(state.requestActive && sent == 2 && state.lastRequestedRemoteRequestId != stale,
            "clipboard retry reused request");
    const auto reply =
        w::parseFarsPacketResult(w::makeFormatDataBody("remote", "clip", stale, "text/plain", "stale")).value();
    require(s::handleClipboardPacket(id, key, "local", state, services, reply.klass, reply.payload, errors),
            "reply unrecognized");
    require(!state.remotePending && state.requestActive, "stale clipboard reply accepted");
    writes = false;
    now += 300s;
    require(!s::serviceClipboardSession(id, key, "local", state, services, errors), "clipboard write failure ignored");
    require(failed == 1 && canceled == 1 && !state.requestActive && state.clipboardSessionFailed,
            "clipboard failure did not cancel host work");
    s::resetClipboardSession(state, services);
    require(canceled == 2 && !state.clipboardSessionFailed, "clipboard reset did not invalidate work");
}

void lifecycle() {
    Harness h;
    h.boot(true);
    h.connect();
    h.settings();
    require(h.session.snapshot().readiness.settingsFinalized(), "inbound settings not finalized");
    require(!h.session.snapshot().readiness.ready(), "Settings alone made inbound ready");
    accepted(h.session.receive(w::makeHeartbeatFrame(1, 2, h.session.sessionKeyId(), h.session.sessionKey()), h.now));
    require(!h.session.snapshot().readiness.ready(), "inbound heartbeat made ready");
    h.owner();
    require(h.session.snapshot().readiness.ready(), "owner did not make inbound ready");
    accepted(h.session.requestSwitch({}, h.now));
    require(h.session.snapshot().localSwitchPending, "switch not pending");
    h.session.close();
    require(!h.session.snapshot().readiness.ready() && !h.session.snapshot().localSwitchPending,
            "close retained ready/switch state");
    require(h.session.sessionKey().empty() && !h.session.nextDeadline(), "close retained keys/deadlines");
    const auto notifications = h.count<s::SessionEvent>();
    h.session.close();
    require(h.count<s::SessionEvent>() == notifications, "close is not idempotent");
    require(!h.session.tick(h.now), "closed session accepted timer");
    require(!h.session.start(h.now), "closed session restarted");
}

void failures() {
    Harness failedWrite(s::SessionMode::SavedReconnect);
    failedWrite.writes = false;
    require(!failedWrite.session.start(failedWrite.now), "initial write failure accepted");
    require(!failedWrite.session.snapshot().connected, "write failure retained connection");
    Harness failedSave;
    failedSave.boot();
    failedSave.saves = false;
    failedSave.connect();
    failedSave.settings();
    failedSave.owner();
    require(!failedSave.session.snapshot().peer.confirmed && !failedSave.session.snapshot().readiness.ready(),
            "save failure confirmed pair");
    Harness throwing;
    throwing.boot();
    throwing.throwOnWrite = true;
    const auto body = throwing.codec.deviceConnectBody(false, "windows", 1).value();
    require(!throwing.session.receive(throwing.device(body, w::DevicePacketProfile::Connect), throwing.now),
            "sink exception escaped Result");
    require(!throwing.session.snapshot().connected, "sink exception retained connection");
    throwing.session.close();
    require(throwing.session.sessionKey().empty(), "exception cleanup retained keys");
}

void packetDiagnostics() {
    Harness h(s::SessionMode::SavedReconnect);
    h.boot();
    h.connect();
    h.settings();
    auto logged = [&](const std::string& message, bool error) {
        return std::any_of(h.actions.begin(), h.actions.end(), [&](const auto& action) {
            const auto* diagnostic = std::get_if<s::Diagnostic>(&action);
            return diagnostic && diagnostic->message == message && diagnostic->error == error;
        });
    };
    require(logged("received DeviceData(ServerDeviceConnectPacket)", false), "connect receipt not diagnosed");
    require(logged("received DeviceData(SettingsPacket)", false), "Settings receipt not diagnosed");
    auto invalidConnect = h.codec.deviceConnectBody(true, "windows", 1).value();
    invalidConnect.back() = '\n';
    accepted(h.session.receive(h.device(invalidConnect, w::DevicePacketProfile::Connect), h.now));
    require(logged("DeviceConnect rejected: invalid DeviceConnect payload", true), "connect rejection silent");
    const auto other = w::ProtocolContext::create({w::hexToBytes("1112131415161718"), {}}).value();
    const auto body = other.deviceConnectBody(true, "windows", 1).value();
    const auto wrongIdentity = other
                                   .deviceFrame(body, 1, w::DevicePacketProfile::Connect, h.config.bootstrapId,
                                                h.config.bootstrapKey, h.session.sessionKeyId(), h.session.sessionKey())
                                   .value();
    accepted(h.session.receive(wrongIdentity, h.now));
    require(logged("DeviceData rejected: DeviceData payload identity invalid", true), "DeviceData rejection silent");
    auto damaged = h.device(body);
    damaged.back() ^= 1;
    accepted(h.session.receive(damaged, h.now));
    require(logged("Flow frame rejected: authentication failed", true), "authentication rejection silent");
    const auto unknownKey = w::makeHeartbeatFrame(1, 2, Bytes(32, 'x'), h.session.sessionKey());
    accepted(h.session.receive(unknownKey, h.now));
    require(logged("Flow frame rejected: unknown key identifier", true), "key rejection silent");
    require(!h.session.snapshot().readiness.ready(), "rejected packets authorized readiness");
    require(h.session.snapshot().connected, "diagnostics changed rejection policy");
}

void provisionalReconnectNeedsSettings() {
    auto config = Harness::configuration(s::SessionMode::SavedReconnect);
    config.peer.confirmed = false;
    Harness h(std::move(config));
    h.boot();
    h.connect();
    auto echo = [&] {
        accepted(
            h.session.receive(w::makeHeartbeatFrame(1, 2, h.session.sessionKeyId(), h.session.sessionKey()), h.now));
    };
    for (unsigned i = 0; i < 6; ++i) {
        h.now.monotonic += 15s;
        echo();
        require(!h.session.snapshot().peer.confirmed && !h.session.snapshot().readiness.ready(),
                "heartbeat-only provisional reconnect bypassed Settings confirmation");
    }
    require(h.session.snapshot().settingsReplies == 0 && !h.session.snapshot().settingsReceived,
            "heartbeat-only reconnect invented Settings");
    h.settings();
    require(h.session.snapshot().peer.confirmed && h.session.snapshot().settingsReplies == 1 &&
                h.session.snapshot().settingsReceived,
            "matching peer Settings did not confirm provisional reconnect");
    echo();
    require(h.session.snapshot().readiness.ready(), "confirmed reconnect did not become ready");
}

void occupiedThirdSlotSettings() {
    for (const auto mode : {s::SessionMode::SavedReconnect, s::SessionMode::FreshPairing}) {
        auto config = Harness::configuration(mode);
        config.peer.confirmed = false;
        config.localKeyboardChannel = 0;
        Harness h(std::move(config));
        h.boot();
        h.connect();
        const w::SettingsPacket incoming{"windows",
                                         1,
                                         1,
                                         "linux",
                                         0,
                                         w::unsetSettingsKeyboardChannel(),
                                         16018,
                                         true,
                                         true,
                                         {{false, 0, w::unsetSettingsKeyboardChannel(), "linux", 1},
                                          {false, 1, 1, "windows", 1},
                                          {false, 2, 2, "third-peer", 1}}};
        const auto packet = h.device(h.codec.settingsBody(incoming).value());
        const auto replyBegin = h.actions.size();
        accepted(h.session.receive(packet, h.now));
        require(h.session.snapshot().peer.confirmed && h.session.snapshot().settingsReplies == 1,
                "occupied third slot blocked Settings confirmation/reply");
        require(!h.session.snapshot().readiness.ready(), "Settings bypassed owner/heartbeat readiness gate");
        const auto sent = std::find_if(h.actions.begin() + replyBegin, h.actions.end(), [](const auto& action) {
            const auto* frame = std::get_if<s::SendFrame>(&action);
            return frame && frame->kind == s::SendFrame::Kind::Settings;
        });
        require(sent != h.actions.end(), "confirmed topology produced no Settings reply");
        w::Frame envelope;
        Bytes plaintext;
        require(w::parseMarconiFrame(std::get<s::SendFrame>(*sent).bytes, &envelope) &&
                    w::decryptAesGcm(envelope, h.session.sessionKey(), &plaintext),
                "cannot decode Settings reply");
        const auto outer = w::parsePlaintextFarsPacket(plaintext);
        const auto inner = h.codec.devicePacket(outer.payload(), h.config.bootstrapId, h.config.bootstrapKey).value();
        const auto reply = h.codec.settings(inner.payload).value();
        require(reply.counter == 16018 && reply.rows.size() == 3 && reply.rows[0].hostName == "linux" &&
                    reply.rows[0].keyboardChannel == 0 && reply.rows[2].hostName == "third-peer" &&
                    reply.rows[2].channel == 2 && reply.rows[2].keyboardChannel == 2,
                "reply lost counter, local keyboard zero or third peer");
        accepted(h.session.receive(packet, h.now));
        require(h.session.snapshot().settingsReplies == 1, "duplicate Settings exceeded one-reply budget");
        accepted(
            h.session.receive(w::makeHeartbeatFrame(1, 2, h.session.sessionKeyId(), h.session.sessionKey()), h.now));
        require(h.session.snapshot().readiness.ready(), "occupied third-slot session never became ready");
        require(h.count<s::SwitchDevice>() == 0, "Settings confirmation triggered HID switching");
    }
}

void vacantLocalRowSettings() {
    for (const auto mode : {s::SessionMode::FreshPairing, s::SessionMode::SavedReconnect}) {
        for (const bool confirm : {false, true}) {
            auto config = Harness::configuration(mode);
            config.peer.confirmed = false;
            config.localKeyboardChannel = 0;
            Harness h(std::move(config));
            h.boot();
            h.connect();
            const w::SettingsPacket incoming{"windows",
                                             1,
                                             1,
                                             "",
                                             0,
                                             w::unsetSettingsKeyboardChannel(),
                                             16070,
                                             true,
                                             true,
                                             {{false, 0, w::unsetSettingsKeyboardChannel(), "", 1},
                                              {false, 1, 1, "windows", 1},
                                              {false, 2, w::unsetSettingsKeyboardChannel(), "", 1}},
                                             w::SettingsPreferences{"vertical", true, true, false, false, true, true}};
            const auto body = h.codec.settingsBody(incoming).value();
            const auto decoded = h.codec.settings(w::parseFarsPacketResult(body).value().payload).value();
            require(decoded.senderChannel == 1, "Settings decoder lost the sender channel");
            const auto packet = h.device(body);
            const auto replyBegin = h.actions.size();
            accepted(h.session.receive(packet, h.now));
            const auto snapshot = h.session.snapshot();
            require(snapshot.settingsReceived && snapshot.settingsReplies == 1 && !snapshot.peer.confirmed &&
                        snapshot.peer.settingsCounter == 16071 && !snapshot.phaseComplete &&
                        !snapshot.readiness.settingsFinalized() && !snapshot.readiness.ready(),
                    "vacant local row was deferred, falsely confirmed, or completed pairing");
            const auto sent = std::find_if(h.actions.begin() + replyBegin, h.actions.end(), [](const auto& action) {
                const auto* frame = std::get_if<s::SendFrame>(&action);
                return frame && frame->kind == s::SendFrame::Kind::Settings;
            });
            require(sent != h.actions.end(), "vacant row produced no correction");
            w::Frame envelope;
            Bytes plaintext;
            require(w::parseMarconiFrame(std::get<s::SendFrame>(*sent).bytes, &envelope) &&
                        w::decryptAesGcm(envelope, h.session.sessionKey(), &plaintext),
                    "cannot decode correction");
            const auto outer = w::parsePlaintextFarsPacket(plaintext);
            const auto inner =
                h.codec.devicePacket(outer.payload(), h.config.bootstrapId, h.config.bootstrapKey).value();
            const auto reply = h.codec.settings(inner.payload).value();
            require(reply.senderChannel == 0 && reply.counter == 16071 && reply.rows.size() == 3 &&
                        reply.rows[0].hostName == "linux" && reply.rows[0].keyboardChannel == 0 &&
                        reply.rows[1].hostName == "windows" && reply.rows[1].keyboardChannel == 1 &&
                        reply.rows[2].hostName.empty(),
                    "correction changed native row/channel/revision encoding");
            require(reply.preferences.layout == "vertical" && reply.preferences.on && reply.preferences.ctrlKey &&
                        !reply.preferences.copyPaste && !reply.preferences.dragDrop && reply.preferences.hotCorners &&
                        reply.preferences.keyboardLink,
                    "correction overwrote peer preferences with builder defaults");
            accepted(h.session.receive(packet, h.now));
            h.owner();
            accepted(h.session.receive(w::makeHeartbeatFrame(1, 2, h.session.sessionKeyId(), h.session.sessionKey()),
                                       h.now));
            require(h.session.snapshot().settingsReplies == 1 && !h.session.snapshot().peer.confirmed &&
                        !h.session.snapshot().phaseComplete && !h.session.snapshot().readiness.ready() &&
                        !h.session.snapshot().readiness.outboundHandoffCompleted(h.session.snapshot().peer, false),
                    "duplicate/owner/heartbeat completed an unconfirmed correction");
            if (confirm) {
                auto confirmation = incoming;
                confirmation.peerHostName = "linux";
                confirmation.peerKeyboardChannel = 0;
                accepted(h.session.receive(h.device(h.codec.settingsBody(confirmation).value()), h.now));
                require(!h.session.snapshot().peer.confirmed && h.session.snapshot().lastSettingsCounter == 16071,
                        "stale named rows confirmed or rolled back a newer correction");
                confirmation.counter = 16071;
                accepted(h.session.receive(h.device(h.codec.settingsBody(confirmation).value()), h.now));
                require(h.session.snapshot().peer.confirmed && h.session.snapshot().settingsReplies == 1,
                        "matching peer rows did not confirm or exceeded the reply budget");
                accepted(h.session.receive(
                    w::makeHeartbeatFrame(1, 3, h.session.sessionKeyId(), h.session.sessionKey()), h.now));
                require(h.session.snapshot().readiness.ready(), "confirmed correction did not become ready");
            } else {
                h.session.close();
                require(!h.session.snapshot().peer.confirmed &&
                            !h.session.snapshot().readiness.outboundHandoffCompleted(h.session.snapshot().peer, false),
                        "EOF after correction was classified as completed pairing");
            }
            require(h.count<s::SwitchDevice>() == 0, "Settings reconciliation triggered physical switching");
        }
    }
}

void initialFreshSettings() {
    for (const auto counter : {0u, 23u}) {
        auto config = Harness::configuration(s::SessionMode::FreshPairing);
        config.peer.settingsCounter = counter;
        Harness h(std::move(config));
        h.boot();
        auto settingsCount = [&] {
            return std::count_if(h.actions.begin(), h.actions.end(), [](const auto& action) {
                const auto* frame = std::get_if<s::SendFrame>(&action);
                return frame && frame->kind == s::SendFrame::Kind::Settings;
            });
        };
        require(settingsCount() == 0, "Settings announcement preceded ServerDeviceConnect");
        auto invalid = h.codec.deviceConnectBody(true, "windows", 1).value();
        invalid.back() = '\n';
        accepted(h.session.receive(h.device(invalid, w::DevicePacketProfile::Connect), h.now));
        const auto client = h.codec.deviceConnectBody(false, "windows", 1).value();
        accepted(h.session.receive(h.device(client, w::DevicePacketProfile::Connect), h.now));
        require(settingsCount() == 0, "invalid/client connect triggered fresh Settings announcement");
        h.connect();
        require(settingsCount() == 1 && h.session.snapshot().settingsReplies == 0 &&
                    !h.session.snapshot().settingsReceived && !h.session.snapshot().peer.confirmed &&
                    !h.session.snapshot().phaseComplete && !h.session.snapshot().readiness.settingsFinalized(),
                "fresh announcement missing or treated as a reply/confirmation");
        const auto* sent = std::get_if<s::SendFrame>(&h.actions.back());
        if (!sent || sent->kind != s::SendFrame::Kind::Settings) {
            const auto found = std::find_if(h.actions.rbegin(), h.actions.rend(), [](const auto& action) {
                const auto* frame = std::get_if<s::SendFrame>(&action);
                return frame && frame->kind == s::SendFrame::Kind::Settings;
            });
            require(found != h.actions.rend(), "startup Settings frame missing");
            sent = std::get_if<s::SendFrame>(&*found);
        }
        w::Frame envelope;
        Bytes plaintext;
        require(w::parseMarconiFrame(sent->bytes, &envelope) &&
                    w::decryptAesGcm(envelope, h.session.sessionKey(), &plaintext),
                "invalid startup envelope");
        const auto outer = w::parsePlaintextFarsPacket(plaintext);
        const auto inner = h.codec.devicePacket(outer.payload(), h.config.bootstrapId, h.config.bootstrapKey).value();
        const auto value = h.codec.settings(inner.payload).value();
        require(value.counter == counter && value.senderChannel == 0 && value.rows.size() == 3 &&
                    value.rows[0].hostName == "linux" && value.rows[1].hostName.empty() &&
                    value.rows[2].hostName.empty() &&
                    value.rows[1].keyboardChannel == w::unsetSettingsKeyboardChannel() &&
                    value.rows[2].keyboardChannel == w::unsetSettingsKeyboardChannel(),
                "startup announcement invented a peer row or revision increment");
        h.connect();
        require(settingsCount() == 1, "duplicate ServerDeviceConnect repeated startup Settings");
        h.owner();
        accepted(
            h.session.receive(w::makeHeartbeatFrame(1, 5, h.session.sessionKeyId(), h.session.sessionKey()), h.now));
        require(!h.session.snapshot().readiness.outboundHandoffCompleted(h.session.snapshot().peer, false),
                "startup announcement plus owner/heartbeat falsely completed pairing");
        const w::SettingsPacket confirmation{"windows",
                                             1,
                                             w::unsetSettingsKeyboardChannel(),
                                             "linux",
                                             0,
                                             w::unsetSettingsKeyboardChannel(),
                                             std::max(5u, counter),
                                             true,
                                             true,
                                             {}};
        accepted(h.session.receive(h.device(h.codec.settingsBody(confirmation).value()), h.now));
        require(h.session.snapshot().peer.confirmed && h.session.snapshot().settingsReplies == 1,
                "startup announcement consumed the negotiation reply budget");
        h.connect();
        require(h.session.snapshot().peer.confirmed && settingsCount() == 2,
                "duplicate ServerDeviceConnect reset confirmed pairing or sent another announcement");
        require(h.count<s::SwitchDevice>() == 0, "startup announcement triggered a device switch");
    }
    Harness failed(s::SessionMode::FreshPairing);
    failed.boot();
    failed.writes = false;
    const auto body = failed.codec.deviceConnectBody(true, "windows", 1).value();
    const auto result = failed.session.receive(failed.device(body, w::DevicePacketProfile::Connect), failed.now);
    require((!result || !result.value()) && !failed.session.snapshot().connected &&
                !failed.session.snapshot().peer.confirmed && failed.session.snapshot().settingsReplies == 0 &&
                failed.count<s::LocalSettingsUpdated>() == 0,
            "failed initial Settings write continued or completed the fresh session");
}

void deviceSettingsSurviveRemoval() {
    const auto keyboard = w::hexToBytes("1112131415161718");
    auto config = Harness::configuration(s::SessionMode::SavedReconnect);
    config.identity.keyboard = keyboard;
    config.localKeyboardChannel = 0;
    Harness paired(std::move(config));
    paired.boot();
    paired.connect();
    paired.settings();
    paired.owner();
    const auto pairedBody = retainedSettings(paired);
    require(decodeSettings(paired, pairedBody).counter == 5, "accepted Settings snapshot lost its revision");
    accepted(paired.session.removePeer());
    const auto removedBody = retainedSettings(paired);
    const auto removed = decodeSettings(paired, removedBody);
    require(removed.counter == 6 && removed.senderChannel == 0 && !removed.keyboardIdentity &&
                !removed.preferences.keyboardLink && removed.rows.size() == 3 && removed.rows[0].hostName == "linux" &&
                removed.rows[0].keyboardChannel == w::unsetSettingsKeyboardChannel() &&
                removed.rows[1].hostName.empty() && removed.rows[2].hostName.empty(),
            "removal erased the device revision or retained peer/keyboard authorization");
    require(!paired.session.snapshot().peer.valid && paired.count<s::ForgetPeer>() == 1,
            "device Settings retention prevented actual peer removal");

    for (const bool restoreKeyboard : {false, true}) {
        auto freshConfig = Harness::configuration(s::SessionMode::FreshPairing);
        freshConfig.peer = {};
        freshConfig.localSettingsBody = removedBody;
        if (restoreKeyboard) {
            freshConfig.identity.keyboard = keyboard;
            freshConfig.localKeyboardChannel = 0;
        } else {
            freshConfig.localKeyboardChannel = w::unsetSettingsKeyboardChannel();
        }
        Harness fresh(std::move(freshConfig));
        require(!fresh.session.snapshot().peer.valid, "device history resurrected a saved peer");
        fresh.boot();
        fresh.connect();
        const auto announced = decodeSettings(fresh, retainedSettings(fresh));
        require(announced.counter == (restoreKeyboard ? 7u : 6u) && announced.rows[0].hostName == "linux" &&
                    announced.rows[1].hostName.empty() && announced.rows[2].hostName.empty() &&
                    !announced.preferences.keyboardLink,
                "fresh announcement reset removal history, invented peers, or changed retained preferences");
        require(restoreKeyboard ? announced.keyboardIdentity == keyboard && announced.rows[0].keyboardChannel == 0
                                : !announced.keyboardIdentity &&
                                      announced.rows[0].keyboardChannel == w::unsetSettingsKeyboardChannel(),
                "device keyboard restoration did not follow available identity/channel knowledge");
        require(!fresh.session.snapshot().peer.confirmed && fresh.session.snapshot().peer.settingsCounter == 0 &&
                    fresh.session.snapshot().lastSettingsCounter == 0 && !fresh.session.snapshot().settingsReceived &&
                    fresh.session.snapshot().settingsReplies == 0 && !fresh.session.snapshot().phaseComplete,
                "retained device revision bypassed pairing or changed no-Settings continuation eligibility");
    }

    auto retainedConfig = Harness::configuration(s::SessionMode::FreshPairing);
    retainedConfig.peer = {};
    retainedConfig.identity.keyboard = keyboard;
    retainedConfig.localKeyboardChannel = 0;
    retainedConfig.localSettingsBody = pairedBody;
    Harness unchanged(std::move(retainedConfig));
    unchanged.boot();
    unchanged.connect();
    require(decodeSettings(unchanged, retainedSettings(unchanged)).counter == 5,
            "unchanged retained Settings revision was incremented merely for transmission");

    for (const auto mode : {s::SessionMode::Inbound, s::SessionMode::SavedReconnect}) {
        Harness incoming(mode);
        incoming.boot();
        incoming.connect();
        const auto removal = incoming.codec.removalBody(1, 0, 99).value();
        const auto result = incoming.session.receive(incoming.device(removal), incoming.now);
        require(result && !result.value(), "received removal did not close the session");
        const auto snapshot = decodeSettings(incoming, retainedSettings(incoming));
        require(snapshot.counter == 99 && snapshot.senderChannel == 0 && snapshot.rows[0].hostName == "linux" &&
                    snapshot.rows[1].hostName.empty() && snapshot.rows[2].hostName.empty() &&
                    !incoming.session.snapshot().peer.valid,
                "received removal lost device history or retained pairing");
    }
}

void deviceSettingsValidationAndOutputBoundary() {
    Harness writer(s::SessionMode::SavedReconnect);
    writer.boot();
    writer.connect();
    writer.settings();
    const auto original = retainedSettings(writer);
    writer.writes = false;
    require(!writer.session.refreshSettings() && retainedSettings(writer) == original,
            "rejected refresh overwrote accepted device history");
    writer.writes = true;
    accepted(writer.session.refreshSettings());
    require(decodeSettings(writer, retainedSettings(writer)).counter == 6,
            "accepted refresh did not retain its transmitted revision");

    Harness inbound;
    inbound.boot();
    inbound.connect();
    inbound.settings();
    require(decodeSettings(inbound, retainedSettings(inbound)).counter == 6,
            "inbound history retained received revision instead of transmitted reply revision");

    auto protocol = w::ProtocolContext::create(writer.config.identity).value();
    w::SettingsPacket retained{
        .localHostName = "linux",
        .localChannel = 0,
        .peerHostName = {},
        .counter = 123,
        .localEnabled = false,
        .templateRows = {},
        .preferences = w::SettingsPreferences{.layout = "vertical",
                                              .on = false,
                                              .ctrlKey = true,
                                              .copyPaste = false,
                                              .dragDrop = false,
                                              .hotCorners = true,
                                              .keyboardLink = false},
    };
    const auto body = protocol.settingsBody(retained).value();
    auto config = Harness::configuration(s::SessionMode::FreshPairing);
    config.peer = {};
    config.localSettingsBody = body;
    Harness fresh(config);
    fresh.boot();
    fresh.connect();
    require(retainedSettings(fresh) == body && !fresh.session.snapshot().peer.confirmed,
            "unchanged startup lost exact preferences/row enable state or confirmed a peer");

    const auto packet = w::parseFarsPacketResult(body).value();
    for (const auto& invalid :
         {Bytes("invalid"), body + "trailing", w::makeFarsPacket("SettingsPacket", 2, packet.payload)}) {
        config.localSettingsBody = invalid;
        Harness rejected(config);
        rejected.boot();
        rejected.connect();
        require(decodeSettings(rejected, retainedSettings(rejected)).counter == 0 &&
                    !rejected.session.snapshot().peer.confirmed,
                "invalid retained Settings became current device history or pairing authority");
    }
    for (const bool differentHost : {false, true}) {
        auto changed = retained;
        if (differentHost)
            changed.localHostName = "different-local-host";
        else
            changed.localChannel = 1;
        config.localSettingsBody = protocol.settingsBody(changed).value();
        Harness mismatch(config);
        mismatch.boot();
        const auto connect = mismatch.codec.deviceConnectBody(true, "windows", 1).value();
        const auto result =
            mismatch.session.receive(mismatch.device(connect, w::DevicePacketProfile::Connect), mismatch.now);
        require(result && !result.value() && mismatch.count<s::LocalSettingsUpdated>() == 0 &&
                    !mismatch.session.snapshot().peer.confirmed,
                "incompatible local role silently transplanted retained topology");
    }

    Harness reconciled(s::SessionMode::FreshPairing);
    reconciled.boot();
    reconciled.connect();
    w::SettingsPacket confirmation{
        .localHostName = "windows",
        .localChannel = 1,
        .peerHostName = {},
        .counter = 9,
        .templateRows = {},
        .preferences = retained.preferences,
    };
    confirmation.preferences->on = true;
    accepted(reconciled.session.receive(reconciled.device(reconciled.codec.settingsBody(confirmation).value()),
                                        reconciled.now));
    require(decodeSettings(reconciled, retainedSettings(reconciled)).counter == 10,
            "local row correction was not retained");
    const auto frames = reconciled.count<s::SendFrame>();
    confirmation.peerHostName = "linux";
    confirmation.counter = 11;
    accepted(reconciled.session.receive(reconciled.device(reconciled.codec.settingsBody(confirmation).value()),
                                        reconciled.now));
    const auto applied = decodeSettings(reconciled, retainedSettings(reconciled));
    require(applied.counter == 11 && applied.senderChannel == 0 && applied.preferences.layout == "vertical" &&
                reconciled.session.snapshot().peer.confirmed && reconciled.count<s::SendFrame>() == frames,
            "confirmation without a reply lost adopted history or introduced another wire message");
}

void vacantLocalRowFailures() {
    for (const auto mode : {s::SessionMode::FreshPairing, s::SessionMode::SavedReconnect}) {
        for (const bool failWrite : {false, true}) {
            auto config = Harness::configuration(mode);
            config.peer.confirmed = false;
            Harness h(std::move(config));
            h.boot();
            h.connect();
            w::SettingsPacket incoming{"windows", 1,    1,    "", 0, w::unsetSettingsKeyboardChannel(),
                                       16070,     true, true, {}};
            h.writes = !failWrite;
            accepted(h.session.receive(h.device(h.codec.settingsBody(incoming).value()), h.now));
            require(h.session.snapshot().settingsReplies == (failWrite ? 0u : 1u),
                    "failed reconciliation write consumed the reply budget");
            h.writes = true;
            if (!failWrite) {
                h.saves = false;
                incoming.peerHostName = "linux";
                incoming.counter = 16071;
                accepted(h.session.receive(h.device(h.codec.settingsBody(incoming).value()), h.now));
            }
            h.owner();
            accepted(h.session.receive(w::makeHeartbeatFrame(1, 4, h.session.sessionKeyId(), h.session.sessionKey()),
                                       h.now));
            const auto snapshot = h.session.snapshot();
            require(!snapshot.peer.confirmed && !snapshot.phaseComplete && !snapshot.readiness.ready() &&
                        !snapshot.readiness.outboundHandoffCompleted(snapshot.peer, false),
                    "failed correction write/confirmation persistence was classified as successful pairing");
            require(h.count<s::SwitchDevice>() == 0, "failed reconciliation triggered switching");
        }
    }
}

void namedHostUpdatesAndSettingsOutcomes() {
    Harness h;
    h.boot();
    h.connect();
    h.settings();
    const auto keyboard = w::hexToBytes("1112131415161718");
    h.session.updateHostState({
        .peer = h.session.snapshot().peer,
        .localKeyboardChannel = 0,
        .keyboardLinkTail = {},
        .keyboardIdentity = keyboard,
        .keyboardSerialIdentity = keyboard,
        .lastSettingsCounter = 10,
    });
    require(h.session.identity().keyboard == keyboard && h.session.snapshot().lastSettingsCounter == 10,
            "named host update lost identity/counter");
    h.saves = false;
    const auto partial = h.session.updatePeerSettings(false);
    require(partial && partial.value() == s::PeerSettingsOutcome::AppliedButNotPersisted,
            "persistence failure not distinguished from write failure");
    require(!h.session.snapshot().peer.enabled && h.session.snapshot().lastSettingsCounter == 11,
            "partial Settings success lost runtime state");
    h.writes = false;
    const auto rejected = h.session.updatePeerSettings(true);
    require(!rejected && rejected.error().code() == logi::core::ErrorCode::Io,
            "write failure reported as partial persistence success");
    require(!h.session.snapshot().peer.enabled && h.session.snapshot().lastSettingsCounter == 11,
            "failed write changed runtime Settings");
    h.writes = h.saves = true;
    const auto applied = h.session.updatePeerSettings(true);
    require(applied && applied.value() == s::PeerSettingsOutcome::Applied, "Settings update not committed");
    h.session.updateHostState(h.session.snapshot().peer, 0, {}, keyboard, keyboard, 20);
    require(h.session.snapshot().lastSettingsCounter == 20, "positional host-update compatibility lost");
    accepted(h.session.setPeerEnabled(false));
    require(h.session.snapshot().lastSettingsCounter == 21, "boolean Settings compatibility lost");
}

void explicitSettingsPreserveTopology() {
    for (const auto mode : {s::SessionMode::Inbound, s::SessionMode::SavedReconnect, s::SessionMode::FreshPairing}) {
        for (const unsigned localChannel : {0u, 2u, 3u}) {
            auto config = Harness::configuration(mode);
            config.localChannel = localChannel;
            config.localKeyboardChannel = 0;
            config.identity.keyboard = w::hexToBytes("1112131415161718");
            Harness h(config);
            h.boot();
            h.connect();
            const unsigned thirdChannel = localChannel == 2 ? 0 : 2;
            w::SettingsPacket incoming{
                .localHostName = "windows",
                .localChannel = 1,
                .localKeyboardChannel = 1,
                .peerHostName = "linux",
                .peerChannel = localChannel,
                .peerKeyboardChannel = 0,
                .counter = 100,
                .peerEnabled = false,
                .templateRows = {{false, thirdChannel, 2, "third-host", 0},
                                 {false, 1, 1, "windows", 1},
                                 {false, localChannel, 0, "linux", 0}},
                .preferences = w::SettingsPreferences{"vertical", true, true, false, false, true, true},
            };
            accepted(h.session.receive(h.device(h.codec.settingsBody(incoming).value()), h.now));
            const auto check = [&](bool enabled, unsigned keyboardChannel, unsigned counter) {
                const auto sent = sentSettings(h);
                require(sent.counter == counter && sent.senderChannel == localChannel && sent.rows.size() == 3 &&
                            sent.rows[0].hostName == "third-host" && sent.rows[0].channel == thirdChannel &&
                            sent.rows[0].keyboardChannel == 2 && sent.rows[0].enabled == 0 &&
                            sent.rows[1].hostName == "windows" && sent.rows[1].channel == 1 &&
                            sent.rows[1].keyboardChannel == 1 && (sent.rows[1].enabled != 0) == enabled &&
                            sent.rows[2].hostName == "linux" && sent.rows[2].channel == localChannel &&
                            sent.rows[2].keyboardChannel == keyboardChannel && sent.rows[2].enabled == 0,
                        "explicit Settings changed an unrelated row, mapping, enabled flag or revision");
                require(sent.preferences.layout == "vertical" && sent.preferences.on && sent.preferences.ctrlKey &&
                            !sent.preferences.copyPaste && !sent.preferences.dragDrop && sent.preferences.hotCorners &&
                            sent.preferences.keyboardLink && sent.keyboardIdentity == config.identity.keyboard,
                        "explicit Settings lost snapshot preferences/keyboard identity");
            };
            // Exhaust ordinary reply budgets, then receive a newer table that
            // must remain available to explicit edits without another reply.
            incoming.counter = 110;
            incoming.templateRows[0].hostName = "new-third";
            accepted(h.session.receive(h.device(h.codec.settingsBody(incoming).value()), h.now));
            const auto replies = h.session.snapshot().settingsReplies;
            incoming.counter = 120;
            incoming.templateRows[0].hostName = "third-host";
            accepted(h.session.receive(h.device(h.codec.settingsBody(incoming).value()), h.now));
            require(h.session.snapshot().settingsReplies == replies, "fixture did not exhaust ordinary reply budget");
            const auto next = h.session.snapshot().lastSettingsCounter + 1;
            const auto before = retainedSettings(h);
            h.writes = false;
            require(
                !h.session.refreshSettings() && !h.session.updatePeerSettings(false) && retainedSettings(h) == before,
                "rejected edits replaced retained Settings");
            h.writes = true;
            const auto disabled = h.session.updatePeerSettings(false);
            require(disabled && disabled.value() == s::PeerSettingsOutcome::Applied, "peer disable failed");
            check(false, 0, next);
            accepted(h.session.refreshSettings());
            check(false, 0, next + 1);
            const auto enabled = h.session.updatePeerSettings(true);
            require(enabled && enabled.value() == s::PeerSettingsOutcome::Applied, "peer enable failed");
            check(true, 0, next + 2);

            const auto history = retainedSettings(h);
            const auto changes = h.count<s::LocalSettingsUpdated>();
            h.writes = false;
            require(!h.session.refreshSettings() && !h.session.updatePeerSettings(false) &&
                        retainedSettings(h) == history && h.count<s::LocalSettingsUpdated>() == changes &&
                        h.session.snapshot().peer.enabled && h.session.snapshot().lastSettingsCounter == next + 2,
                    "rejected explicit Settings changed accepted history/runtime state");
            h.writes = true;
            accepted(h.session.refreshSettings());
            check(true, 0, next + 3);
            incoming.counter = 110;
            incoming.templateRows[0].hostName = "stale-third";
            accepted(h.session.receive(h.device(h.codec.settingsBody(incoming).value()), h.now));
            h.session.updateHostState(h.session.snapshot().peer, 2, {}, config.identity.keyboard,
                                      config.identity.keyboard);
            accepted(h.session.refreshSettings());
            check(true, 2, next + 4);
            h.session.updateHostState(h.session.snapshot().peer, w::unsetSettingsKeyboardChannel(), {}, {}, {});
            accepted(h.session.refreshSettings());
            const auto removed = sentSettings(h);
            require(!removed.keyboardIdentity && !removed.preferences.keyboardLink &&
                        removed.rows[2].keyboardChannel == w::unsetSettingsKeyboardChannel() &&
                        removed.rows[0].hostName == "third-host" && removed.rows[0].enabled == 0 &&
                        removed.preferences.layout == "vertical" && !removed.preferences.copyPaste,
                    "device refresh lost keyboard removal or changed unrelated topology/preferences");
            const auto explicitCounter = h.session.updatePeerSettings(false, 500);
            require(explicitCounter && explicitCounter.value() == s::PeerSettingsOutcome::Applied &&
                        sentSettings(h).counter == 500 && !sentSettings(h).keyboardIdentity,
                    "explicit counter update lost its revision or restored a removed keyboard");
            h.session.updateHostState(h.session.snapshot().peer, 0, {}, config.identity.keyboard,
                                      config.identity.keyboard);
            accepted(h.session.refreshSettings());
            check(false, 0, 501);
        }
    }

    for (const bool invalid : {false, true}) {
        auto config = Harness::configuration(s::SessionMode::Inbound);
        if (invalid)
            config.localSettingsBody = "invalid Settings";
        Harness h(config);
        h.boot();
        h.connect();
        const auto frames = h.count<s::SendFrame>();
        const auto refresh = h.session.refreshSettings();
        const auto update = h.session.updatePeerSettings(false);
        require(!refresh && !update && refresh.error().code() == logi::core::ErrorCode::Protocol &&
                    update.error().code() == logi::core::ErrorCode::Protocol && h.count<s::SendFrame>() == frames &&
                    h.count<s::LocalSettingsUpdated>() == 0,
                "missing/invalid snapshot synthesized and sent a replacement topology");
    }

    for (const bool duplicateHost : {false, true}) {
        auto config = Harness::configuration(s::SessionMode::Inbound);
        const auto codec = w::ProtocolContext::create(config.identity).value();
        w::SettingsPacket retained{
            .localHostName = "linux",
            .localChannel = 0,
            .peerHostName = {},
            .counter = 100,
            .templateRows = {{false, 0, 0, "linux", 1},
                             {false, 1, 1, duplicateHost ? "windows" : "unknown-peer", 1},
                             {false, 2, 2, duplicateHost ? "linux" : "third-host", 1}},
        };
        config.localSettingsBody = codec.settingsBody(retained).value();
        Harness h(config);
        h.boot();
        h.connect();
        const auto frames = h.count<s::SendFrame>();
        require(
            !h.session.refreshSettings() && !h.session.updatePeerSettings(false) && h.count<s::SendFrame>() == frames,
            "ambiguous or wrong-peer retained topology authorized an explicit replacement");
    }
}

void namedProgressAndSwitchSubmissions() {
    Harness starting;
    const auto begun = starting.session.begin(starting.now);
    require(begun && begun.value() == s::SessionProgress::Connected && !starting.session.snapshot().readiness.ready(),
            "typed start conflated connection and readiness");
    const auto partial = starting.session.processInput("p", starting.now);
    require(partial && partial.value() == s::SessionProgress::Connected, "partial input closed the typed connection");
    const auto timeout = starting.session.advance({starting.now.monotonic + 16s, 116}, s::TickMode::TransportBusy);
    require(timeout && timeout.value() == s::SessionProgress::Closed, "typed timer lost connection-closed outcome");
    require(!starting.session.advance(starting.now), "typed timer lost NotConnected errors");

    Harness deferred(s::SessionMode::FreshPairing);
    deferred.boot();
    const auto count = deferred.count<s::SendFrame>();
    const auto queued = deferred.session.submitSwitch({}, deferred.now);
    require(queued && queued.value() == s::SwitchSubmission::Deferred && deferred.count<s::SendFrame>() == count,
            "typed switch lost deferred owner-handshake result");
    Harness ready;
    ready.boot();
    ready.connect();
    ready.settings();
    ready.owner();
    const auto invalid = ready.session.submitSwitch({.direction = 2, .notBefore = {}}, ready.now);
    require(!invalid && invalid.error().code() == logi::core::ErrorCode::InvalidArgument,
            "typed switch changed argument errors");
    const auto submitted = ready.session.submitSwitch({}, ready.now);
    require(submitted && submitted.value() == s::SwitchSubmission::FramesAccepted,
            "typed switch lost local frame acceptance result");
    ready.writes = false;
    const auto rejected = ready.session.submitSwitch({}, ready.now);
    require(rejected && rejected.value() == s::SwitchSubmission::TransportRejected,
            "typed switch lost transport rejection outcome");
}

void peerReturnPreservesLocalSwitching() {
    for (auto mode : {s::SessionMode::Inbound, s::SessionMode::SavedReconnect}) {
        Harness h(mode);
        h.boot();
        h.connect();
        h.settings();
        h.owner();
        h.actions.clear();
        accepted(h.session.requestSwitch({.notBefore = {}, .tag = 17}, h.now));
        require(h.count<s::SwitchDevice>() == 1, "departure lost optimistic HID switching");
        const auto optimistic = std::get<s::SwitchDevice>(h.actions.back());
        require(optimistic.toPeer && optimistic.source == s::SwitchDevice::Source::Optimistic &&
                    optimistic.channel == 1 && optimistic.requestTag == 17,
                "departure optimistic switch changed");
        accepted(
            h.session.receive(h.device(w::makeSetCurrentHostBody(1), w::DevicePacketProfile::SetCurrentHost), h.now));
        require(h.count<s::SwitchAcknowledged>() == 1 && h.count<s::SwitchDevice>() == 2,
                "departure acknowledgement lost HID switching");
        const auto acknowledged = std::get<s::SwitchDevice>(h.actions.back());
        require(acknowledged.toPeer && acknowledged.source == s::SwitchDevice::Source::Acknowledgement &&
                    acknowledged.channel == 1 && acknowledged.requestTag == 17,
                "departure acknowledgement switch changed");

        accepted(h.session.requestSwitch({.adaptiveRetry = true, .notBefore = {}, .tag = 18}, h.now));
        for (unsigned direction : {0u, 1u}) {
            h.actions.clear();
            accepted(h.session.receive(
                h.device(w::makeInitiateFlowBody(direction, 0.5f), w::DevicePacketProfile::InitiateReverse), h.now));
            require(!h.session.snapshot().localSwitchPending, "peer return retained a pending departure");
            require(h.count<s::PeerFlowMove>() == 1 && h.count<s::PeerSwitchSignal>() == 1 &&
                        h.count<s::CancelDeviceSwitches>() == 1 && h.count<s::SendFrame>() == 1,
                    "peer return lost move notification, cancellation or ACK");
            require(h.count<s::SwitchDevice>() == 1, "peer return lost local HID switching");
            const auto returned = std::get<s::SwitchDevice>(h.actions.back());
            require(
                !returned.toPeer && returned.source == s::SwitchDevice::Source::PeerInitiate && returned.channel == 1,
                "peer return changed local HID destination or source");
            const auto cancel = std::find_if(h.actions.begin(), h.actions.end(), [](const auto& action) {
                return std::holds_alternative<s::CancelDeviceSwitches>(action);
            });
            const auto sent = std::find_if(h.actions.begin(), h.actions.end(), [](const auto& action) {
                return std::holds_alternative<s::SendFrame>(action);
            });
            require(cancel < sent, "return ACK preceded cancellation of stale HID work");
            require(std::holds_alternative<s::SwitchDevice>(h.actions.back()), "return HID switch preceded ACK");
            const auto& ack = std::get<s::SendFrame>(*sent);
            require(ack.kind == s::SendFrame::Kind::SetCurrentHost, "return sent the wrong ACK kind");
            w::Frame frame;
            Bytes plaintext;
            require(
                w::parseMarconiFrame(ack.bytes, &frame) && w::decryptAesGcm(frame, h.session.sessionKey(), &plaintext),
                "cannot decode return ACK");
            const auto outer = w::parsePlaintextFarsPacket(plaintext);
            const auto inner = h.codec.devicePacket(outer.payload(), h.config.bootstrapId, h.config.bootstrapKey);
            require(inner && inner.value().klass == "SetCurrentHostPacket" && inner.value().payload == Bytes(4, '\0'),
                    "return ACK changed local keyboard/mouse destination zero");
            require(h.session.ownership().host() == "windows", "return ACK invented local ownership");
            h.now.monotonic += 100ms;
            accepted(h.session.tick(h.now));
            require(h.count<s::SendFrame>() == 1 && h.count<s::SwitchDevice>() == 1,
                    "peer return left a departure retry or delayed HID switch");
        }
        h.session.observeMouse(0);
        accepted(h.session.tick(h.now));
        require(h.session.ownership().host() == "linux", "observed return no longer publishes local ownership");
    }
}

void timersAndModes() {
    for (auto mode :
         {s::SessionMode::SavedReconnect, s::SessionMode::FreshPairing, s::SessionMode::PostRemovePairing}) {
        Harness h(mode);
        h.boot();
        h.connect();
        require(h.session.snapshot().peerChannelKnown, "outbound DeviceConnect ignored");
        if (mode != s::SessionMode::SavedReconnect)
            continue;
        h.settings();
        require(!h.session.snapshot().readiness.ready(), "saved Settings changed readiness early");
        accepted(h.session.requestSwitch({}, h.now));
        require(!h.session.snapshot().localSwitchPending, "switch sent before owner");
        h.owner();
        require(h.session.snapshot().localSwitchPending && h.session.snapshot().readiness.ready(),
                "owner did not flush switch");
        const auto sent = h.count<s::SendFrame>();
        h.now.monotonic += 75ms;
        accepted(h.session.tick(h.now, s::TickMode::TransportBusy));
        require(h.count<s::SendFrame>() == sent, "busy transport originated retry");
        accepted(h.session.tick(h.now, false));
        require(h.count<s::SendFrame>() == sent, "boolean busy-tick compatibility lost");
        accepted(h.session.tick(h.now, s::TickMode::TransportIdle));
        require(h.count<s::SendFrame>() == sent + 1, "adaptive retry missing");
        accepted(h.session.tick(h.now));
        require(h.count<s::SendFrame>() == sent + 1, "adaptive retry repeated");
        const auto ack = h.device(w::makeSetCurrentHostBody(1), w::DevicePacketProfile::SetCurrentHost);
        accepted(h.session.receive(ack + ack, h.now));
        require(h.count<s::SwitchAcknowledged>() == 1, "coalesced duplicate ACK acknowledged twice");
        h.session.setEnabled(false);
        require(!h.session.requestSwitch({}, h.now), "disabled session accepted switch");
    }
    Harness timeout;
    accepted(timeout.session.start(timeout.now));
    require(timeout.session.nextDeadline() == timeout.now.monotonic + 15s, "handshake deadline missing");
    timeout.now.monotonic += 15s;
    const auto expired = timeout.session.tick(timeout.now);
    require(expired && !expired.value(), "handshake timeout ignored");
    Harness partial;
    partial.boot();
    partial.connect();
    accepted(partial.session.receive("x", partial.now));
    partial.now.monotonic += 30s;
    const auto partialExpired = partial.session.tick(partial.now);
    require(partialExpired && !partialExpired.value(), "partial-frame timeout ignored");
}

void reentrancy() {
    Harness h;
    h.onWrite = [&] {
        require(!h.session.tick(h.now), "sink reentry accepted");
        const auto key = h.session.sessionKey();
        h.session.close();
        require(h.session.sessionKey() == key, "reentrant close cleared live keys");
    };
    h.boot();
    h.connect();
}

void identities() {
    const auto first = w::hexToBytes("0102030405060708");
    const auto second = w::hexToBytes("1112131415161718");
    auto a = w::ProtocolContext::create({first, first}).value();
    auto b = w::ProtocolContext::create({second, second}).value();
    const auto baselineA = a.deviceConnectBody(false, "host", 1).value();
    const auto baselineB = b.deviceConnectBody(false, "host", 1).value();
    require(baselineA != baselineB, "identities not encoded");
    const auto previous = w::legacyIdentitySnapshot();
    w::setConfiguredDeviceIdentity(first);
    require(w::makeClientDeviceConnectBody("host", 1) == baselineA, "legacy connect encoding changed");
    w::setConfiguredKeyboardIdentity(first);
    const w::SettingsPacket settings{"host", 0, 0, "peer", 1, 1, 5, true, true, {}};
    const auto settingsA = a.settingsBody(settings).value();
    require(settingsA == w::makeSettingsBody("host", 0, "peer", 1, 5, true, true, 0, 1),
            "legacy Settings encoding changed");
    const auto settingsPayload = w::parseFarsPacketResult(settingsA).value().payload;
    require(a.settings(settingsPayload).value().keyboardIdentity == first, "context keyboard identity not encoded");
    require(!b.settings(settingsPayload), "different device accepted Settings");
    w::setConfiguredDeviceIdentity(second);
    w::setConfiguredKeyboardIdentity(second);
    require(a.settingsBody(settings).value() == settingsA, "global setters changed instance Settings");
    const Bytes keyId(32, 'i'), key(32, 'k');
    auto discovery = a.discoveryFrame(w::DiscoveryKind::Initiate, "host", 0, keyId, key).value();
    w::Frame envelope;
    Bytes plaintext;
    require(w::parseMarconiFrame(discovery, &envelope) && w::decryptAesGcm(envelope, key, &plaintext),
            "context discovery frame invalid");
    require(w::parsePlaintextFarsPacket(plaintext).payload().starts_with(first), "discovery used global identity");
    const auto frame = a.deviceFrame(settingsA, 0, w::DevicePacketProfile::Settings, keyId, key, keyId, key).value();
    require(w::parseMarconiFrame(frame, &envelope) && w::decryptAesGcm(envelope, key, &plaintext),
            "context DeviceData frame invalid");
    const auto payload = w::parsePlaintextFarsPacket(plaintext).payload();
    require(a.devicePacket(payload, keyId, key).value().payload == settingsPayload, "DeviceData inner frame changed");
    require(!b.devicePacket(payload, keyId, key), "DeviceData accepted wrong device identity");
    auto check = [](const w::ProtocolContext& codec, const Bytes& baseline) {
        for (unsigned i = 0; i < 100; ++i)
            require(codec.deviceConnectBody(false, "host", 1).value() == baseline, "instance identity leaked");
    };
    auto task = std::async(std::launch::async, [&] { check(a, baselineA); });
    check(b, baselineB);
    task.get();
    w::setConfiguredDeviceIdentity(previous.device);
    w::setConfiguredKeyboardIdentity(previous.keyboard);
    require(!w::ProtocolContext::create({"short", {}}), "invalid identity accepted");
}

void selectiveRemovalPreservesNativeTable() {
    auto config = Harness::configuration(s::SessionMode::SavedReconnect);
    config.coordinatedPeers = true;
    config.peer.settingsCounter = 100;
    const auto codec = w::ProtocolContext::create(config.identity).value();
    const w::DecodedSettings base{
        .counter = 100,
        .rows = {{false, 0, 2, "linux", 1}, {false, 1, 0, "windows", 0}, {false, 2, 1, "third", 1}},
        .keyboardIdentity = w::hexToBytes("0102030405060708"),
        .senderChannel = 0,
        .preferences = {"vertical", true, true, false, false, true, true},
    };
    const auto decode = [&](const Bytes& body) {
        return codec.settings(w::parseFarsPacketResult(body).value().payload).value();
    };
    const auto assertFields = [&](const w::DecodedSettings& table, const w::DecodedSettings& expected) {
        require(table.keyboardIdentity == expected.keyboardIdentity && table.preferences.layout == "vertical" &&
                    table.preferences.on && table.preferences.ctrlKey && !table.preferences.copyPaste &&
                    !table.preferences.dragDrop && table.preferences.hotCorners && table.preferences.keyboardLink,
                "selective removal rewrote Settings options or keyboard identity");
        for (std::size_t i = 0; i < table.rows.size(); ++i)
            require(table.rows[i].channel == expected.rows[i].channel &&
                        table.rows[i].keyboardChannel == expected.rows[i].keyboardChannel &&
                        table.rows[i].enabled == expected.rows[i].enabled,
                    "selective removal rewrote non-host row fields");
    };
    for (const unsigned target : {1u, 2u}) {
        const auto bodies = codec.hostRemovalBodies(base, "linux", 0, base.rows[target].hostName, target).value();
        const auto wire = decode(bodies.broadcastBody);
        const auto local = decode(bodies.localBody);
        assertFields(wire, base);
        assertFields(local, base);
        require(wire.rows[target].hostName == "--remove-from-flow" && local.rows[target].hostName.empty() &&
                    wire.rows[3 - target].hostName == base.rows[3 - target].hostName &&
                    local.rows[3 - target].hostName == wire.rows[3 - target].hostName && wire.counter == 101 &&
                    local.counter == 101 && wire.rows[0].hostName == "linux",
                "outgoing native removal corrupted target, survivor or revision");
    }
    auto invalid = base;
    invalid.counter = std::numeric_limits<std::uint32_t>::max();
    require(!codec.hostRemovalBodies(invalid, "linux", 0, "windows", 1), "removal revision wrapped");
    invalid = base;
    invalid.rows[2].hostName = "windows";
    require(!codec.hostRemovalBodies(invalid, "linux", 0, "windows", 1), "ambiguous target accepted");
    invalid.rows[2].channel = 1;
    require(!codec.settingsTableBody(invalid), "duplicate channels serialized");
    invalid.rows.pop_back();
    require(!codec.settingsTableBody(invalid), "incomplete Settings table serialized");
    config.localSettingsBody = codec.settingsTableBody(base).value();
    for (const bool own : {false, true}) {
        for (const bool stale : {false, true}) {
            Harness h(config);
            h.boot();
            h.connect();
            h.actions.clear();
            auto incoming = base;
            incoming.senderChannel = 1;
            incoming.counter = stale ? 99 : 101;
            incoming.rows[own ? 0 : 2].hostName = "--remove-from-flow";
            if (stale)
                incoming.rows[1].keyboardChannel = 2;  // Must retain current zero mapping.
            accepted(h.session.receive(h.device(codec.settingsTableBody(incoming).value()), h.now));
            require(!h.count<s::SendFrame>() && !h.count<s::ForgetPeer>() && h.session.snapshot().removed == own,
                    "received marker replied or closed the wrong connection");
            require(h.count<s::SettingsRemovalApplied>() == (own || !stale ? 1 : 0),
                    "stale/own marker produced the wrong removal event");
            if (!own && stale)
                continue;
            const auto retained = decode(retainedSettings(h));
            assertFields(retained, base);
            require(retained.senderChannel == 0 && retained.counter == (stale ? 100 : 101) &&
                        retained.rows[0].hostName == "linux" && retained.rows[2].hostName.empty() &&
                        retained.rows[1].hostName == (own ? "" : "windows"),
                    "incoming removal failed to normalize exact native host scope");
        }
    }
}

void savedReconnectWaitsForFirstPeerHeartbeat() {
    for (const bool heartbeatArrives : {false, true}) {
        auto config = Harness::configuration(s::SessionMode::SavedReconnect);
        config.coordinatedPeers = true;
        config.handshakeTimeout = 15s;
        config.heartbeatInterval = 15s;
        Harness h(config);
        h.boot();
        h.connect();
        h.now.monotonic += 3s;
        h.settings();
        const auto replyAt = h.now.monotonic;
        require(!h.session.snapshot().readiness.ready() && h.session.nextDeadline() == replyAt + 45s,
                "saved readiness timeout did not start at the Settings reply");
        const auto sent = h.count<s::SendFrame>();
        h.now.monotonic += 20s;
        accepted(h.session.tick(h.now));
        require(h.count<s::SendFrame>() == sent && !h.session.snapshot().readiness.ready(),
                "saved reconnect injected a heartbeat or assumed readiness");
        if (heartbeatArrives) {
            accepted(h.session.receive(
                w::makeHeartbeatFrame(100, 123, h.session.sessionKeyId(), h.session.sessionKey()), h.now));
            require(h.session.snapshot().readiness.ready() && h.count<s::SendFrame>() == sent + 1,
                    "first heartbeat after old deadline did not produce an echo and readiness");
        } else {
            h.now.monotonic = replyAt + 45s;
            const auto result = h.session.tick(h.now);
            require(result && !result.value() && h.session.snapshot().peer.confirmed,
                    "missing peer heartbeat did not expire the tunnel without unpairing");
        }
    }
}

int main() {
    try {
        lifecycle();
        failures();
        packetDiagnostics();
        provisionalReconnectNeedsSettings();
        occupiedThirdSlotSettings();
        vacantLocalRowSettings();
        initialFreshSettings();
        deviceSettingsSurviveRemoval();
        deviceSettingsValidationAndOutputBoundary();
        vacantLocalRowFailures();
        namedHostUpdatesAndSettingsOutcomes();
        explicitSettingsPreserveTopology();
        selectiveRemovalPreservesNativeTable();
        namedProgressAndSwitchSubmissions();
        peerReturnPreservesLocalSwitching();
        timersAndModes();
        savedReconnectWaitsForFirstPeerHeartbeat();
        reentrancy();
        identities();
        ownershipContinuity();
        clipboardClockAndCorrelation();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
