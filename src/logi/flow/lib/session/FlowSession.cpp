// SPDX-License-Identifier: GPL-2.0-or-later

#include "logi/flow/lib/session/FlowSessionInternal.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace logi::flow::session {

SessionTime SessionTime::now() {
    return {
        .monotonic = Clock::now(),
        .unixSeconds =
            std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
                .count(),
    };
}

void FlowSession::Impl::cancelSwitch() {
    state.localSwitchPending = false;
    switching.retryRequest.reset();
    switching.retryAt.reset();
    switching.queuedRequest.reset();
    switching.tag = 0;
}

void FlowSession::Impl::stop() {
    if (!state.connected)
        return;
    state.connected = false;
    state.active = false;
    cancelSwitch();
    handshake.clientHello.reset();
    handshake.clientObject.clear();
    input.clear();
    globals.reset();
    timers.partialFrameSince.reset();
    refresh();
    emit(CancelDeviceSwitches{});
    event(SessionEvent::Kind::Closed);
}

bool FlowSession::Impl::send(const Bytes& bytes, SendFrame::Kind kind, SendFailurePolicy failure) {
    if (bytes.empty() || !sink(SessionAction(SendFrame{.bytes = bytes, .kind = kind}))) {
        preparedSettingsBody.clear();
        log("Flow frame preparation/output failed", true);
        if (failure == SendFailurePolicy::CloseSession)
            stop();
        return false;
    }
    if (kind == SendFrame::Kind::Settings || kind == SendFrame::Kind::Removal) {
        auto body = std::exchange(preparedSettingsBody, {});
        if (!body.empty())
            rememberSettings(body, kind == SendFrame::Kind::Removal);
    }
    return true;
}

bool FlowSession::Impl::send(Result<Bytes> bytes, SendFrame::Kind kind, SendFailurePolicy failure) {
    if (!bytes) {
        preparedSettingsBody.clear();
        log(bytes.error().message(), true);
        if (failure == SendFailurePolicy::CloseSession)
            stop();
        return false;
    }
    return send(bytes.value(), kind, failure);
}

bool FlowSession::Impl::persist(PeerState peer) {
    if (!sink(SessionAction(PersistPeer{peer}))) {
        log("failed to save peer state", true);
        return false;
    }
    state.peer = std::move(peer);
    return true;
}

Result<Bytes> FlowSession::Impl::device(const Bytes& body, wire::DevicePacketProfile profile, const Bytes& tail) {
    preparedSettingsBody.clear();
    auto frame =
        codec->deviceFrame(body, slot(), profile, config.bootstrapId, config.bootstrapKey, keyId, key.asBytes(), tail);
    if (frame && profile == wire::DevicePacketProfile::Settings && decodedSettingsBody(body))
        preparedSettingsBody = body;
    return frame;
}

bool FlowSession::Impl::confirmPending(std::uint32_t counter) {
    if (!negotiation.pendingPeer)
        return SessionReadiness::paired(state.peer);
    auto confirmed = *negotiation.pendingPeer;
    confirmed.confirmed = true;
    confirmed.settingsCounter = counter;
    if (!persist(confirmed))
        return false;
    negotiation.pendingPeer.reset();
    log(inbound() ? "saved finalized inbound peer" : "saved finalized outbound peer");
    return true;
}

void FlowSession::Impl::ownerPacket(const Bytes& payload) {
    const auto parsed = wire::parseSetOwnerPayloadResult(payload);
    if (!parsed)
        return;
    owner.observeRemote(parsed.value());
    log("received SetOwner previous=" + parsed.value().previousHostName +
        " previousOs=" + std::to_string(parsed.value().previousOs) + " current=" + parsed.value().currentHostName +
        " currentOs=" + std::to_string(parsed.value().currentOs));
    state.readiness.noteOwnerHandshake();
    refresh();
    event(SessionEvent::Kind::OwnerHandshake);
    if (saved())
        flushSwitch();
    else if (!inbound() && negotiation.pairingComplete)
        completePhase();
}

void FlowSession::Impl::heartbeat(const Bytes& body) {
    if (!send(wire::makeHeartbeatEchoFrame(body, keyId, key.asBytes()), SendFrame::Kind::Heartbeat,
              peerReplyFailurePolicy()))
        return;
    log(inbound() ? "echoed HeartbeatPacket" : "echoed outbound HeartbeatPacket");
    if (inbound())
        return;
    if (postRemove() && negotiation.postRemoveSettingsSent && !negotiation.pairingComplete &&
        !negotiation.postRemoveOwnerSent &&
        send(wire::makeGlobalSetOwnerFrame(config.localHostName, keyId, key.asBytes()), SendFrame::Kind::Owner,
             SendFailurePolicy::KeepSession)) {
        negotiation.postRemoveOwnerSent = true;
        negotiation.pairingComplete = true;
    }
    state.readiness.noteHeartbeatEchoed();
    state.peerChannelKnown = true;
    refresh();
    timers.lastHeartbeatAt = time.monotonic;
    event(SessionEvent::Kind::OwnerHandshake);
    if (saved())
        flushSwitch();
    else if (negotiation.pairingComplete)
        completePhase();
}

void FlowSession::Impl::packet(const wire::PlaintextFarsPacket& parsed) {
    if (state.removed)
        return;
    const auto& klass = parsed.klass();
    if (klass == "DeviceDataPacket") {
        const auto inner = codec->devicePacket(parsed.payload(), config.bootstrapId, config.bootstrapKey);
        if (!inner) {
            log("DeviceData rejected: " + inner.error().message(), true);
            return;
        }
        if (inner.value().klass == "ClientDeviceConnectPacket" ||
            (!inbound() && inner.value().klass == "ServerDeviceConnectPacket")) {
            log("received DeviceData(" + inner.value().klass + ")");
            connectedDevice(inner.value().payload, inner.value().klass == "ServerDeviceConnectPacket");
        } else if (inner.value().klass == "SettingsPacket") {
            log("received DeviceData(SettingsPacket)");
            receivedSettings(inner.value().payload, parsed.payload());
        } else if (inner.value().klass == "InitiateFlowPacket" || inner.value().klass == "SetCurrentHostPacket") {
            switchPacket(inner.value());
        } else if (wire::isClipboardPacket(inner.value().klass)) {
            emit(ClipboardPacket{inner.value()});
        }
    } else if (klass == "GlobalDataPacket") {
        auto result = globals.accept(parsed.payload(), time.monotonic);
        if (!result) {
            log("GlobalData rejected: " + result.error().message(), true);
            return;
        }
        if (!result.value())
            return;
        const auto& inner = result.value()->inner;
        if (inner.klass == "SetOwnerPacket")
            ownerPacket(inner.payload);
        else if (wire::isClipboardPacket(inner.klass))
            emit(ClipboardPacket{inner});
    } else if (klass == "HeartbeatPacket") {
        heartbeat(parsed.body);
    }
}

void FlowSession::Impl::frame(const Bytes& raw) {
    wire::Frame decoded;
    Bytes plaintext;
    if (!wire::parseMarconiFrame(raw, &decoded)) {
        log("Flow frame rejected: invalid Marconi envelope", true);
        return;
    }
    const bool boot = decoded.keyId == config.bootstrapId;
    if (!boot && (keyId.empty() || decoded.keyId != keyId)) {
        log("Flow frame rejected: unknown key identifier", true);
        return;
    }
    if (!wire::decryptAesGcm(decoded, boot ? config.bootstrapKey : key.asBytes(), &plaintext)) {
        log("Flow frame rejected: authentication failed", true);
        return;
    }
    auto parsed = wire::parsePlaintextFarsPacket(plaintext);
    if (parsed.parsed())
        timers.lastReceivedUnixSeconds = time.unixSeconds;
    else
        log("Flow frame rejected: invalid FARS packet", true);
    if (boot)
        bootstrap(parsed);
    else {
        if (parsed.parsed())
            timers.lastSessionFrameAt = time.monotonic;
        ++state.frames;
        packet(parsed);
    }
}

void FlowSession::Impl::publishOwner() {
    const bool eligible = inbound() ? state.readiness.settingsFinalized()
                                    : SessionReadiness::paired(state.peer) &&
                                          (saved() ? state.settingsReplies > 0 : state.readiness.settingsFinalized());
    if (!enabled || !state.peer.enabled || !eligible || !owner.pendingLocalClaim() || keyId.empty())
        return;
    const auto claim = owner.localClaim(config.localHostName);
    if (send(wire::makeGlobalSetOwnerFrame(config.localHostName, claim, keyId, key.asBytes()),
             SendFrame::Kind::Owner)) {
        owner.commitLocalClaim(config.localHostName);
        log("sent SetOwner local mouse previous=" + claim.previousHostName +
            " previousOs=" + std::to_string(claim.previousOs) + " current=" + claim.currentHostName +
            " currentOs=" + std::to_string(claim.currentOs));
        if (inbound()) {
            state.readiness.noteOwnerHandshake();
            refresh();
        }
    }
}

bool FlowSession::Impl::tick(SessionTime now, TickMode mode) {
    time = now;
    const bool idle = mode == TickMode::TransportIdle;
    const auto handshake = handshakeDeadline();
    if ((handshake && now.monotonic >= *handshake) ||
        (timers.partialFrameSince && now.monotonic - *timers.partialFrameSince >= config.partialFrameTimeout)) {
        log(handshake && now.monotonic >= *handshake ? "Flow handshake readiness timed out"
                                                     : "Flow partial frame timed out",
            true);
        stop();
        return false;
    }
    if (const auto deadline = idleDeadline(); deadline && now.monotonic >= *deadline) {
        log("Flow established session stopped receiving authenticated traffic", true);
        stop();
        return false;
    }
    publishOwner();
    if (!enabled || !state.peer.enabled)
        cancelSwitch();
    else
        flushSwitch();
    if (idle && state.connected && switching.retryRequest && switching.retryAt &&
        time.monotonic >= *switching.retryAt && state.localSwitchPending) {
        const auto request = *switching.retryRequest;
        switching.retryRequest.reset();
        switching.retryAt.reset();
        static_cast<void>(initiate(request));
    }
    if (idle && inbound() && !keyId.empty() && time.monotonic - timers.lastHeartbeatAt >= config.heartbeatInterval) {
        static_cast<void>(
            send(wire::makeHeartbeatFrame(timers.lastReceivedUnixSeconds, time.unixSeconds, keyId, key.asBytes()),
                 SendFrame::Kind::Heartbeat, SendFailurePolicy::KeepSession));
        timers.lastHeartbeatAt = time.monotonic;
    }
    return state.connected;
}

std::optional<Clock::time_point> FlowSession::Impl::idleDeadline() const {
    if (!state.readiness.ready() || config.establishedIdleTimeout.count() <= 0 || !timers.lastSessionFrameAt)
        return std::nullopt;
    return *timers.lastSessionFrameAt + config.establishedIdleTimeout;
}

std::optional<Clock::time_point> FlowSession::Impl::handshakeDeadline() const {
    const auto identifyBy = timers.startedAt + config.handshakeTimeout;
    if (!state.peerChannelKnown)
        return identifyBy;
    if (!config.coordinatedPeers || !saved() || state.readiness.ready() || state.removed)
        return std::nullopt;
    if (!state.peer.confirmed)
        return identifyBy;
    if (!timers.savedSettingsRepliedAt)
        return identifyBy;
    // A saved outbound reconnect stays passive after its Settings reply.
    // Give Windows several heartbeat intervals for its first heartbeat or
    // owner announcement instead of expiring at one interval from TCP start.
    return std::max(identifyBy, *timers.savedSettingsRepliedAt + 3 * config.heartbeatInterval);
}

FlowSession::FlowSession(SessionConfig config, SessionSink sink)
    : _impl(std::make_unique<Impl>(std::move(config), std::move(sink))) {
}
FlowSession::~FlowSession() = default;
void FlowSession::holdSettingsEdits(bool hold) {
    if (!_impl->busy)
        _impl->settingsHeld = hold;
}
FlowSession::FlowSession(FlowSession&&) noexcept = default;
FlowSession& FlowSession::operator=(FlowSession&&) noexcept = default;

Result<SessionProgress> FlowSession::begin(SessionTime time) {
    return start(time).transform(
        [](bool connected) { return connected ? SessionProgress::Connected : SessionProgress::Closed; });
}
Result<SessionProgress> FlowSession::processInput(ByteView bytes, SessionTime time) {
    return receive(bytes, time).transform([](bool connected) {
        return connected ? SessionProgress::Connected : SessionProgress::Closed;
    });
}
Result<SessionProgress> FlowSession::advance(SessionTime time, TickMode mode) {
    return tick(time, mode).transform([](bool connected) {
        return connected ? SessionProgress::Connected : SessionProgress::Closed;
    });
}

Result<bool> FlowSession::start(SessionTime time) {
    return _impl->call(
        [&]() -> Result<bool> {
            if (!_impl->begin(time))
                return Error(ErrorCode::InvalidArgument, "invalid session configuration or failed initial write");
            return true;
        },
        CallRequirement::AnyState);
}

Result<bool> FlowSession::receive(ByteView bytes, SessionTime time) {
    return _impl->call([&]() -> Result<bool> {
        _impl->time = time;
        constexpr auto limit = wire::kMaxMarconiFrameBytes + std::size_t{8192};
        if (bytes.size() > limit - _impl->input.size()) {
            _impl->stop();
            return Error(ErrorCode::OutOfRange, "Flow input buffer limit exceeded");
        }
        if (!bytes.empty() && !_impl->timers.partialFrameSince)
            _impl->timers.partialFrameSince = time.monotonic;
        _impl->input.append(bytes);
        Bytes frame;
        while (_impl->state.connected) {
            const auto status = wire::readOneFrame(&_impl->input, &frame);
            if (status == wire::FrameReadStatus::Incomplete)
                break;
            if (status == wire::FrameReadStatus::Invalid) {
                _impl->stop();
                return Error(ErrorCode::Protocol, "invalid or oversized Flow frame");
            }
            _impl->timers.partialFrameSince = _impl->input.empty() ? std::nullopt : std::optional(time.monotonic);
            _impl->frame(frame);
        }
        return _impl->state.connected;
    });
}

Result<bool> FlowSession::tick(SessionTime time, TickMode mode) {
    return _impl->call([&] { return _impl->tick(time, mode); });
}
Result<bool> FlowSession::tick(SessionTime time, bool idle) {
    return tick(time, idle ? TickMode::TransportIdle : TickMode::TransportBusy);
}

Result<SwitchSubmission> FlowSession::submitSwitch(SwitchRequest request, SessionTime time) {
    return _impl->call<SwitchSubmission>([&]() -> Result<SwitchSubmission> {
        if (!_impl->enabled || !_impl->state.peer.enabled || _impl->keyId.empty())
            return Error(ErrorCode::NotConnected, "Flow switching is disabled or keys are unavailable");
        if (request.direction > 1 || !std::isfinite(request.position) || request.position < 0 || request.position > 1 ||
            request.count < 1 || request.count > 10)
            return Error(ErrorCode::InvalidArgument, "invalid Flow switch position/count");
        _impl->time = time;
        if ((!_impl->inbound() && !_impl->state.readiness.ownerHandshakeObserved()) ||
            (request.notBefore && time.monotonic < *request.notBefore)) {
            _impl->switching.queuedRequest = request;
            return SwitchSubmission::Deferred;
        }
        return _impl->sendSwitch(request) ? SwitchSubmission::FramesAccepted : SwitchSubmission::TransportRejected;
    });
}

Result<bool> FlowSession::requestSwitch(SwitchRequest request, SessionTime time) {
    return submitSwitch(request, time).transform([](SwitchSubmission outcome) {
        return outcome != SwitchSubmission::TransportRejected;
    });
}

Result<PeerSettingsOutcome> FlowSession::updatePeerSettings(bool enabled, std::optional<std::uint32_t> counter) {
    return _impl->call<PeerSettingsOutcome>([&]() -> Result<PeerSettingsOutcome> {
        if (!_impl->state.peerChannelKnown || _impl->keyId.empty())
            return Error(ErrorCode::NotConnected, "Flow peer channel/keys unavailable");
        const auto frame = _impl->explicitSettingsFrame(enabled, counter);
        if (!frame)
            return frame.error();
        if (!_impl->send(frame, SendFrame::Kind::Settings, SendFailurePolicy::KeepSession))
            return Error(ErrorCode::Io, "failed to send peer Settings");
        _impl->receivedSettingsSnapshot.reset();
        _impl->state.peer.enabled = enabled;
        const auto sent = _impl->decodedSettingsBody(_impl->localSettingsBody);
        if (!sent)
            return Error(ErrorCode::Protocol, "local Settings snapshot could not be decoded");
        _impl->state.lastSettingsCounter = sent->counter;
        _impl->state.peer.settingsCounter = sent->counter;
        return _impl->persist(_impl->state.peer) ? PeerSettingsOutcome::Applied
                                                 : PeerSettingsOutcome::AppliedButNotPersisted;
    });
}

Result<bool> FlowSession::setPeerEnabled(bool enabled, std::optional<std::uint32_t> counter) {
    return updatePeerSettings(enabled, counter).transform([](PeerSettingsOutcome outcome) {
        return outcome == PeerSettingsOutcome::Applied;
    });
}

Result<bool> FlowSession::refreshSettings() {
    return _impl->call([&]() -> Result<bool> {
        if (!_impl->state.peerChannelKnown || _impl->keyId.empty())
            return Error(ErrorCode::NotConnected, "Flow peer channel/keys unavailable");
        const auto frame = _impl->explicitSettingsFrame({});
        if (!frame)
            return frame.error();
        if (!_impl->send(frame, SendFrame::Kind::Settings, SendFailurePolicy::KeepSession))
            return Error(ErrorCode::Io, "failed to refresh peer Settings");
        _impl->receivedSettingsSnapshot.reset();
        const auto sent = _impl->decodedSettingsBody(_impl->localSettingsBody);
        if (!sent)
            return Error(ErrorCode::Protocol, "local Settings snapshot could not be decoded");
        _impl->state.lastSettingsCounter = sent->counter;
        return true;
    });
}

Result<bool> FlowSession::removePeer() {
    return _impl->call([&]() -> Result<bool> {
        _impl->refresh();
        if (!_impl->state.readiness.ready())
            return Error(ErrorCode::NotConnected, "Flow peer is not ready for removal");
        if (_impl->state.lastSettingsCounter == std::numeric_limits<std::uint32_t>::max())
            return Error(ErrorCode::Protocol, "Settings revision exhausted");
        auto body = _impl->codec->removalBody(_impl->config.localChannel, _impl->state.peerChannel,
                                              _impl->state.lastSettingsCounter + 1);
        if (!body)
            return body.error();
        if (!_impl->send(
                _impl->device(body.value(), wire::DevicePacketProfile::Settings, _impl->config.keyboardLinkTail),
                SendFrame::Kind::Removal))
            return false;
        _impl->removed();
        return true;
    });
}

Result<bool> FlowSession::useLocalSettingsSnapshot(const Bytes& body) {
    return _impl->call([&]() -> Result<bool> {
        const auto decoded = _impl->decodedSettingsBody(body);
        if (!decoded || decoded->senderChannel != _impl->config.localChannel ||
            !_impl->completeUpdateTopology(*decoded))
            return Error(ErrorCode::Protocol, "incompatible shared device Settings snapshot");
        const auto local = _impl->decodedSettingsBody(_impl->localSettingsBody);
        if ((local && decoded->counter < local->counter) ||
            (_impl->receivedSettingsSnapshot && decoded->counter < _impl->receivedSettingsSnapshot->counter))
            return Error(ErrorCode::Protocol, "stale shared device Settings snapshot");
        _impl->localSettingsBody = body;
        _impl->receivedSettingsSnapshot.reset();
        return true;
    });
}

Result<bool> FlowSession::sendSettingsSnapshot(const Bytes& body) {
    return _impl->call([&]() -> Result<bool> { return _impl->sendSettingsSnapshotImpl(body); });
}

std::optional<bool> FlowSession::horizontalPeerOnRight() const {
    const auto settings = _impl->horizontalSettings();
    if (!settings)
        return {};
    const auto [local, peer] = _impl->horizontalHosts(*settings);
    return local < peer;
}

Result<bool> FlowSession::setHorizontalPeerOnRight(bool right) {
    return _impl->call([&]() -> Result<bool> {
        auto settings = _impl->horizontalSettings();
        if (!settings || !_impl->state.readiness.ready())
            return Error(ErrorCode::Protocol, "verified horizontal peer layout unavailable");
        const auto [local, peer] = _impl->horizontalHosts(*settings);
        if ((local < peer) == right)
            return true;
        const auto revision =
            std::max({settings->counter, _impl->state.lastSettingsCounter, _impl->state.peer.settingsCounter});
        if (revision == std::numeric_limits<std::uint32_t>::max())
            return Error(ErrorCode::Protocol, "Settings revision exhausted");
        std::swap(settings->rows[local], settings->rows[peer]);
        settings->counter = revision + 1;
        settings->senderChannel = _impl->config.localChannel;
        const auto body = _impl->codec->settingsTableBody(*settings);
        if (!body)
            return body.error();
        auto sent = _impl->sendSettingsSnapshotImpl(body.value());
        if (!sent || !sent.value())
            return sent;
        _impl->localSettingsBody = body.value();
        _impl->emit(LocalSettingsUpdated{body.value()});
        return true;
    });
}

Result<bool> FlowSession::sendClipboard(const Bytes& body) {
    return _impl->call([&] {
        auto frames = wire::makeGlobalDataFrames(_impl->config.localHostName, body, _impl->keyId, _impl->key.asBytes());
        if (frames.empty())
            return false;
        Bytes bundle;
        for (const auto& frame : frames)
            bundle += frame;
        return _impl->send(bundle, SendFrame::Kind::Clipboard);
    });
}

void FlowSession::close() {
    if (_impl->busy)
        return;
    static_cast<void>(_impl->call(
        [&] {
            _impl->stop();
            return true;
        },
        CallRequirement::AnyState));
    _impl->cancelSwitch();
    _impl->key.clear();
    _impl->keyId.clear();
    _impl->handshake.clientHello.reset();
    _impl->handshake.clientObject.clear();
    _impl->handshake.serverHello.clear();
    _impl->input.clear();
    _impl->globals.reset();
    _impl->timers.partialFrameSince.reset();
}

void FlowSession::setEnabled(bool enabled) {
    if (_impl->busy)
        return;
    _impl->enabled = enabled;
    if (!enabled)
        _impl->cancelSwitch();
}

void FlowSession::observeMouse(std::optional<int> hostIndex) {
    if (!_impl->busy)
        _impl->owner.observeMouse(hostIndex, _impl->slot());
}

void FlowSession::updateHostState(HostStateUpdate update) {
    if (_impl->busy)
        return;
    _impl->state.peer = std::move(update.peer);
    _impl->config.localKeyboardChannel = update.localKeyboardChannel;
    _impl->config.keyboardLinkTail = std::move(update.keyboardLinkTail);
    _impl->config.keyboardSerialIdentity = std::move(update.keyboardSerialIdentity);
    if (update.lastSettingsCounter)
        _impl->state.lastSettingsCounter = *update.lastSettingsCounter;
    _impl->config.identity.keyboard = update.keyboardIdentity;
    if (_impl->codec)
        static_cast<void>(_impl->codec->setKeyboardIdentity(std::move(update.keyboardIdentity)));
}

void FlowSession::updateHostState(const PeerState& peer, std::uint32_t keyboardChannel, Bytes tail, Bytes identity,
                                  Bytes serialIdentity, std::optional<std::uint32_t> counter) {
    updateHostState({
        .peer = peer,
        .localKeyboardChannel = keyboardChannel,
        .keyboardLinkTail = std::move(tail),
        .keyboardIdentity = std::move(identity),
        .keyboardSerialIdentity = std::move(serialIdentity),
        .lastSettingsCounter = counter,
    });
}

std::optional<Clock::time_point> FlowSession::nextDeadline() const {
    if (!_impl->state.connected)
        return std::nullopt;
    auto deadline = _impl->switching.retryAt;
    auto include = [&](Clock::time_point value) {
        if (!deadline || value < *deadline)
            deadline = value;
    };
    if (const auto handshake = _impl->handshakeDeadline())
        include(*handshake);
    if (_impl->timers.partialFrameSince)
        include(*_impl->timers.partialFrameSince + _impl->config.partialFrameTimeout);
    if (const auto idle = _impl->idleDeadline())
        include(*idle);
    if (_impl->inbound() && !_impl->keyId.empty())
        include(_impl->timers.lastHeartbeatAt + _impl->config.heartbeatInterval);
    if ((_impl->inbound() || _impl->state.readiness.ownerHandshakeObserved()) && _impl->switching.queuedRequest &&
        _impl->switching.queuedRequest->notBefore)
        include(*_impl->switching.queuedRequest->notBefore);
    return deadline;
}

const SessionSnapshot& FlowSession::snapshot() const {
    return _impl->state;
}
const FlowOwnership& FlowSession::ownership() const {
    return _impl->owner;
}
FlowOwnership& FlowSession::ownership() {
    return _impl->owner;
}
const wire::ProtocolIdentity& FlowSession::identity() const {
    return _impl->codec ? _impl->codec->identity() : _impl->config.identity;
}
const Bytes& FlowSession::sessionKeyId() const {
    return _impl->keyId;
}
const Bytes& FlowSession::sessionKey() const {
    return _impl->key.asBytes();
}

}  // namespace logi::flow::session
