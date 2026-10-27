#include "logi/flow/cli/InboundSessionRunner.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/ClipboardSessionScope.hpp"
#include "logi/flow/cli/SessionControlHandler.hpp"
#include "logi/flow/cli/SessionEffects.hpp"
#include "logi/flow/cli/SocketUtil.hpp"

#include <sys/socket.h>

#include <algorithm>
#include <array>
#include <cerrno>

namespace logi::flow::cli {

InboundSessionResult runInboundSession(SessionRuntimeContext& ctx, int socket, const std::string& address,
                                       Clock::time_point loopStart, std::int64_t timeoutMs) {
    InboundSessionResult result;
    auto config = makeSessionConfig(ctx, session::SessionMode::Inbound, address);

    bool connected = true;
    SessionReadiness readiness{SessionReadiness::Mode::Inbound};
    std::string peerHostName;
    bool peerChannelKnown = false;
    std::uint32_t peerChannel = 0;
    std::uint32_t peerKeyboardChannel = lib::unsetSettingsKeyboardChannel();
    std::uint32_t lastSettingsCounter = 0;
    HidSwitchPolicy switchPolicy;
    ctx.hidSwitcher.cancelPendingSwitches();
    ctx.hidSwitcher.setPeerKeyboardChannel(peerKeyboardChannel);
    AsyncSessionWriter writer(socket);
    ClipboardSessionScope clipboardScope(ctx.clipboardState);
    SessionEffects effects{
        .socket = socket,
        .localHost = ctx.localHostName,
        .flow = ctx.peerFlow,
        .clipboard = ctx.clipboardState,
        .hid = ctx.hidSwitcher,
        .switchPolicy = switchPolicy,
        .out = ctx.out,
        .err = ctx.err,
        .save = ctx.saveKnownPeerState,
        .forget =
            [&](const PersistedPeerState& removed) {
                forgetSessionPeer(ctx, removed);
                result.unpairRequested = true;
            },
        .lifecycle =
            [&](session::SessionEvent::Kind event, const session::SessionSnapshot&) {
                if (event == session::SessionEvent::Kind::PeerUpdated ||
                    event == session::SessionEvent::Kind::SettingsFinalized) {
                    ctx.reconnectEnabled = ctx.savedPeerReconnectEnabled = !ctx.noReconnect;
                    ctx.savedPeerPresenceEnabled = true;
                }
            },
        .learnKeyboard = ctx.observeKeyboardIdentity,
        .switchSignal = {},
    };
    session::FlowSession protocol(std::move(config), [&](const auto& action) { return effects(action); });
    effects.protocol = &protocol;
    auto sync = [&] {
        const auto& state = protocol.snapshot();
        connected = state.connected;
        readiness = state.readiness;
        ctx.peerState = state.peer;
        peerHostName = state.peerHostName;
        peerChannelKnown = state.peerChannelKnown;
        peerChannel = state.peerChannel;
        peerKeyboardChannel = state.peerKeyboardChannel;
        lastSettingsCounter = state.lastSettingsCounter;
        result.frames = static_cast<int>(state.frames);
        ctx.peerFlow.ownership = protocol.ownership();
    };
    const auto start = protocol.start(session::SessionTime::now());
    if (!start || !start.value())
        return result;
    sync();
    SessionControlHandler control{
        .controlFd = ctx.preSessionControl.controlFd,
        .controlEnabled = ctx.preSessionControl.controlEnabled,
        .connected = connected,
        .unpairRequested = result.unpairRequested,
        .readiness = readiness,
        .peerHostName = peerHostName,
        .peerChannelKnown = peerChannelKnown,
        .peerChannel = peerChannel,
        .peerKeyboardChannel = peerKeyboardChannel,
        .sessionFrames = result.frames,
        .sessionKeyId = protocol.sessionKeyId(),
        .sessionKey = protocol.sessionKey(),
        .sock = socket,
        .peerState = ctx.peerState,
        .lastSettingsCounter = lastSettingsCounter,
        .localChannel = ctx.localChannel,
        .localKeyboardChannel = ctx.localKeyboardChannel,
        .keyboardLinkTail = ctx.keyboardLinkTail,
        .localHostName = ctx.localHostName,
        .bootstrapKeyId = ctx.bootstrapKeyId,
        .bootstrapKey = ctx.bootstrapKey,
        .clipboardState = ctx.clipboardState,
        .dispatcher = ctx.preSessionControl.dispatcher,
        .out = ctx.out,
        .saveKnownPeerState = ctx.saveKnownPeerState,
        .sendInitiateFlowCommand = [&](std::uint32_t direction, float position, int count, bool adaptive,
                                       HidSwitchPolicy policy, std::string* message) {
            switchPolicy = policy;
            const auto sent = protocol.requestSwitch(
                {
                    .direction = direction,
                    .position = position,
                    .count = count,
                    .adaptiveRetry = adaptive,
                    .notBefore = std::nullopt,
                },
                session::SessionTime::now());
            sync();
            if (message)
                *message = sent && sent.value() ? "sent InitiateFlowPacket" : "failed to send InitiateFlowPacket";
            return sent && sent.value();
        }};
    control.protocol = &protocol;
    auto importHost = [&] {
        protocol.updateHostState(sessionHostState(ctx, lastSettingsCounter));
        protocol.setEnabled(control.dispatcher.flowServiceEnabled);
    };
    auto processControl = [&] {
        control.process();
        importHost();
    };
    while ((ctx.runForever || elapsedMs(loopStart) < timeoutMs) && connected && !result.unpairRequested) {
        importHost();
        ctx.hidSwitcher.setEnabled(control.dispatcher.flowServiceEnabled && ctx.peerState.enabled);
        ctx.hidSwitcher.pollOwnership(protocol.ownership(), lib::flowSlotFromLocalChannel(ctx.localChannel), ctx.err);
        const auto tick = protocol.tick(session::SessionTime::now(), session::TickMode::TransportBusy);
        sync();
        if (!tick || !tick.value() ||
            !serviceClipboardSession(socket, protocol.sessionKeyId(), protocol.sessionKey(), ctx.localHostName,
                                     ctx.clipboardState, ctx.err) ||
            !writer.flush())
            break;
        processControl();
        if (!connected || result.unpairRequested)
            break;
        const int maximumWait = std::min(static_cast<int>(ctx.flowSocketReadMs), ctx.hidSwitcher.ownershipPollMs());
        const int wait = sessionWaitMs(protocol, writer.pending(), maximumWait);
        if (!fdReadable(socket, wait)) {
            const auto idle = protocol.tick(session::SessionTime::now());
            sync();
            if (!idle || !idle.value())
                break;
            if (ctx.adState.advertisingActive(ctx.daemonStart))
                ctx.presence.broadcast();
            if ((ctx.udpFd >= 0 && fdReadable(ctx.udpFd, static_cast<int>(ctx.outboundUdpPollMs))) ||
                (ctx.udpPeerFd >= 0 && fdReadable(ctx.udpPeerFd, static_cast<int>(ctx.outboundUdpPollMs))))
                ctx.discovery.drain();
            processControl();
            continue;
        }
        std::array<char, 8192> bytes{};
        const auto count = recv(socket, bytes.data(), bytes.size(), 0);
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            processControl();
            continue;
        }
        if (count <= 0)
            break;
        const auto received =
            protocol.receive({bytes.data(), static_cast<std::size_t>(count)}, session::SessionTime::now());
        sync();
        if (!received || !received.value())
            break;
    }
    result.connected = connected;
    ctx.hidSwitcher.cancelPendingSwitches();
    static_cast<void>(writer.flush());
    protocol.close();
    return result;
}

}  // namespace logi::flow::cli
