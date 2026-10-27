#include "logi/flow/lib/session/FlowSession.hpp"
#include "logi/flow/lib/session/ClipboardSession.hpp"
#include "logi/flow/lib/protocol/PlaintextPacket.hpp"

#include <algorithm>
#include <future>
#include <iostream>
#include <stdexcept>
#include <sstream>

namespace s = logi::flow::session;
namespace w = logi::flow::lib;
using w::Bytes;
using namespace std::chrono_literals;

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

template<class T> void accepted(const logi::core::Result<T>& result) {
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
    explicit Harness(s::SessionMode mode = s::SessionMode::Inbound)
        : config(configuration(mode)), session(config, [&](const s::SessionAction& action) {
            actions.push_back(action);
            if (std::holds_alternative<s::SendFrame>(action)) {
                if (onWrite)
                    onWrite();
                if (throwOnWrite)
                    throw std::runtime_error("sink failure");
                return writes;
            }
            return !std::holds_alternative<s::PersistPeer>(action) || saves;
        }), codec(w::ProtocolContext::create(config.identity).value()) {}

    template<class T> std::size_t count() const {
        return std::count_if(actions.begin(), actions.end(), [](const auto& action) {
            return std::holds_alternative<T>(action);
        });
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
            const auto& sent = std::get<s::SendFrame>(actions.front());
            w::Frame frame;
            Bytes plaintext;
            require(w::parseMarconiFrame(sent.bytes, &frame) && w::decryptAesGcm(frame, config.bootstrapKey, &plaintext),
                    "cannot decode ClientHello");
            auto server = w::makePeerServerHelloMaterial(w::parsePlaintextFarsPacket(plaintext).body, "windows");
            accepted(session.receive(w::makeServerHelloFrame(server.serverHelloBody, config.bootstrapId,
                                                             config.bootstrapKey), now));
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
        w::SettingsPacket value{"windows", 1, w::unsetSettingsKeyboardChannel(), "linux", 0,
                                w::unsetSettingsKeyboardChannel(), 5, true, true, {}};
        accepted(session.receive(device(codec.settingsBody(value).value()), now));
    }
    void owner() {
        accepted(session.receive(w::makeGlobalSetOwnerFrame("windows", session.sessionKeyId(), session.sessionKey()), now));
    }
};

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
    services.send = [&](const Bytes&) { ++sent; return writes; };
    services.cancelWork = [&] { ++canceled; };
    services.outputFailed = [&] { ++failed; };
    std::ostringstream errors;
    const Bytes id(32, 'i'), key(32, 'k');
    const auto update = w::parseFarsPacketResult(w::makeClipboardUpdateBody("remote", "clip", {"text/plain"})).value();
    require(s::handleClipboardPacket(id, key, "local", state, services, update.klass, update.payload, errors),
            "library clipboard update unrecognized");
    require(state.requestActive && sent == 1 && state.requestDeadline == now + 300s, "injected clipboard deadline ignored");
    const auto stale = state.lastRequestedRemoteRequestId;
    now += 300s;
    require(s::serviceClipboardSession(id, key, "local", state, services, errors), "clipboard retry failed");
    require(state.requestActive && sent == 2 && state.lastRequestedRemoteRequestId != stale, "clipboard retry reused request");
    const auto reply = w::parseFarsPacketResult(w::makeFormatDataBody("remote", "clip", stale, "text/plain", "stale")).value();
    require(s::handleClipboardPacket(id, key, "local", state, services, reply.klass, reply.payload, errors), "reply unrecognized");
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

void namedHostUpdatesAndSettingsOutcomes() {
    Harness h;
    h.boot();
    h.connect();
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
        accepted(h.session.receive(h.device(w::makeSetCurrentHostBody(1), w::DevicePacketProfile::SetCurrentHost), h.now));
        require(h.count<s::SwitchAcknowledged>() == 1 && h.count<s::SwitchDevice>() == 2,
                "departure acknowledgement lost HID switching");
        const auto acknowledged = std::get<s::SwitchDevice>(h.actions.back());
        require(acknowledged.toPeer && acknowledged.source == s::SwitchDevice::Source::Acknowledgement &&
                    acknowledged.channel == 1 && acknowledged.requestTag == 17,
                "departure acknowledgement switch changed");

        accepted(h.session.requestSwitch({.adaptiveRetry = true, .notBefore = {}, .tag = 18}, h.now));
        for (unsigned direction : {0u, 1u}) {
            h.actions.clear();
            accepted(h.session.receive(h.device(w::makeInitiateFlowBody(direction, 0.5f),
                                                w::DevicePacketProfile::InitiateReverse), h.now));
            require(!h.session.snapshot().localSwitchPending, "peer return retained a pending departure");
            require(h.count<s::PeerFlowMove>() == 1 && h.count<s::PeerSwitchSignal>() == 1 &&
                        h.count<s::CancelDeviceSwitches>() == 1 && h.count<s::SendFrame>() == 1,
                    "peer return lost move notification, cancellation or ACK");
            require(h.count<s::SwitchDevice>() == 1, "peer return lost local HID switching");
            const auto returned = std::get<s::SwitchDevice>(h.actions.back());
            require(!returned.toPeer && returned.source == s::SwitchDevice::Source::PeerInitiate &&
                        returned.channel == 1,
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
            require(w::parseMarconiFrame(ack.bytes, &frame) &&
                        w::decryptAesGcm(frame, h.session.sessionKey(), &plaintext), "cannot decode return ACK");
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
    for (auto mode : {s::SessionMode::SavedReconnect, s::SessionMode::FreshPairing, s::SessionMode::PostRemovePairing}) {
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
        require(h.session.snapshot().localSwitchPending && h.session.snapshot().readiness.ready(), "owner did not flush switch");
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

int main() {
    try {
        lifecycle();
        failures();
        namedHostUpdatesAndSettingsOutcomes();
        peerReturnPreservesLocalSwitching();
        timersAndModes();
        reentrancy();
        identities();
        ownershipContinuity();
        clipboardClockAndCorrelation();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
