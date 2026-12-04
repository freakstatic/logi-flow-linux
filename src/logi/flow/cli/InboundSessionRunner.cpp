#include "logi/flow/cli/InboundSessionRunner.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/ClipboardSessionScope.hpp"
#include "logi/flow/cli/DeviceSettingsState.hpp"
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
    HidSwitchPolicy switchPolicy;
    ctx.hidSwitcher.cancelPendingSwitches();
    ctx.hidSwitcher.setPeerKeyboardChannel(lib::unsetSettingsKeyboardChannel());
    AsyncSessionWriter writer(socket);
    ClipboardSessionScope clipboardScope(ctx.clipboardState);
    SessionEffects effects{
        .transport = writer,
        .localHost = ctx.config.localHostName,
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
                    ctx.connection.reconnectEnabled = ctx.connection.savedPeerReconnectEnabled =
                        !ctx.config.noReconnect;
                    ctx.connection.savedPeerPresenceEnabled = true;
                }
            },
        .learnKeyboard = ctx.observeKeyboardIdentity,
        .switchSignal = {},
        .localSettingsUpdated =
            [&](const Bytes& body) {
                if (ctx.deviceSettings)
                    static_cast<void>(ctx.deviceSettings->update(body));
            },
    };
    session::FlowSession protocol(std::move(config), [&](const auto& action) { return effects(action); });
    effects.protocol = &protocol;
    auto sync = [&] {
        const auto& state = protocol.snapshot();
        connected = state.connected;
        ctx.peerState = state.peer;
        result.frames = static_cast<int>(state.frames);
        ctx.peerFlow.ownership = protocol.ownership();
    };
    const auto start = protocol.begin(session::SessionTime::now());
    if (!start || start.value() != session::SessionProgress::Connected)
        return result;
    sync();
    SessionControlHandler control{.controlFd = ctx.preSessionControl.controlFd,
                                  .controlEnabled = ctx.preSessionControl.controlEnabled,
                                  .controlInput = ctx.preSessionControl.controlInput,
                                  .dispatcher = ctx.preSessionControl.dispatcher,
                                  .protocol = protocol,
                                  .transport = writer,
                                  .outbound = false,
                                  .unpairRequested = result.unpairRequested,
                                  .switchPolicy = switchPolicy,
                                  .peerState = ctx.peerState,
                                  .localKeyboardChannel = ctx.localKeyboardChannel,
                                  .keyboardLinkTail = ctx.keyboardLinkTail,
                                  .localHostName = ctx.config.localHostName,
                                  .clipboardState = ctx.clipboardState,
                                  .out = ctx.out};
    auto importHost = [&] {
        protocol.updateHostState(sessionHostState(ctx, protocol.snapshot().lastSettingsCounter));
        protocol.setEnabled(control.dispatcher.flowServiceEnabled);
    };
    auto processControl = [&] {
        if (control.controlInput.hasPendingReplies())
            ctx.discovery.drain();
        control.process();
        importHost();
        sync();
    };
    while ((ctx.config.runForever || elapsedMs(loopStart) < timeoutMs) && connected && !result.unpairRequested) {
        importHost();
        ctx.hidSwitcher.setEnabled(control.dispatcher.flowServiceEnabled && ctx.peerState.enabled);
        ctx.hidSwitcher.pollOwnership(protocol.ownership(), lib::flowSlotFromLocalChannel(ctx.config.localChannel),
                                      ctx.err);
        const auto tick = protocol.advance(session::SessionTime::now(), session::TickMode::TransportBusy);
        sync();
        if (!tick || tick.value() != session::SessionProgress::Connected ||
            !serviceClipboardSession(writer, protocol.sessionKeyId(), protocol.sessionKey(), ctx.config.localHostName,
                                     ctx.clipboardState, ctx.err) ||
            !writer.flush())
            break;
        processControl();
        if (!connected || result.unpairRequested)
            break;
        const int maximumWait =
            std::min(static_cast<int>(ctx.config.flowSocketReadMs), ctx.hidSwitcher.ownershipPollMs());
        const int wait = sessionWaitMs(protocol, writer.pending(), maximumWait);
        if (!fdReadable(socket, wait)) {
            const auto idle = protocol.advance(session::SessionTime::now());
            sync();
            if (!idle || idle.value() != session::SessionProgress::Connected)
                break;
            if (ctx.adState.advertisingActive(ctx.daemonStart))
                ctx.presence.broadcast();
            if ((ctx.udpFd >= 0 && fdReadable(ctx.udpFd, static_cast<int>(ctx.config.outboundUdpPollMs))) ||
                (ctx.udpPeerFd >= 0 && fdReadable(ctx.udpPeerFd, static_cast<int>(ctx.config.outboundUdpPollMs))))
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
            protocol.processInput({bytes.data(), static_cast<std::size_t>(count)}, session::SessionTime::now());
        sync();
        if (!received || received.value() != session::SessionProgress::Connected)
            break;
    }
    result.connected = connected;
    ctx.hidSwitcher.cancelPendingSwitches();
    static_cast<void>(writer.flush());
    protocol.close();
    return result;
}

}  // namespace logi::flow::cli
