#include "logi/flow/cli/OutboundHandshakeRunner.hpp"

#include "logi/flow/cli/CliClipboardAdapter.hpp"
#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/CliServeConfig.hpp"
#include "logi/flow/cli/ClipboardSessionScope.hpp"
#include "logi/flow/cli/DeviceSettingsState.hpp"
#include "logi/flow/cli/PairingCompletionPolicy.hpp"
#include "logi/flow/cli/SessionControlHandler.hpp"
#include "logi/flow/cli/SessionEffects.hpp"
#include "logi/flow/cli/SocketUtil.hpp"
#include "logi/flow/session/FlowSession.hpp"

#include <sys/socket.h>

#include <algorithm>
#include <array>
#include <cerrno>

namespace logi::flow::cli {

std::uint32_t OutboundHandshakeRunner::localFlowSlot() const noexcept {
    return lib::flowSlotFromLocalChannel(lib::FlowChannelId(_context.config.localChannel)).value();
}

bool OutboundHandshakeRunner::udpReadable() const {
    return (_context.udpFd >= 0 && fdReadable(_context.udpFd, static_cast<int>(_context.config.outboundUdpPollMs))) ||
           (_context.udpPeerFd >= 0 &&
            fdReadable(_context.udpPeerFd, static_cast<int>(_context.config.outboundUdpPollMs)));
}

int OutboundHandshakeRunner::run(const std::string& targetIp) {
    auto& ctx = _context;
    auto& active = ctx.outboundSession;
    bool unpairRequested = false;
    HidSwitchPolicy switchPolicy;
    const bool saved = ctx.peerState.valid && !ctx.adState.pairingAdvertiseActive(ctx.daemonStart) &&
                       targetIp == ctx.peerState.peerAddress;
    const bool postRemove = ctx.adState.pairingAdvertiseActive(ctx.daemonStart) && ctx.adState.pairAdvertiseAfterRemove;
    active.clear();
    active.lastPaired = false;
    active.lastHandoffCompleted = false;
    active.lastProvisionalContinuation = false;
    ctx.hidSwitcher.cancelPendingSwitches();
    ctx.hidSwitcher.setPeerKeyboardChannel(lib::unsetSettingsKeyboardChannel());
    ctx.out << "trying outbound connection to " << targetIp << ':' << kFlowTunnelPort << '\n';
    UniqueFd socket(connectTcp(targetIp, kFlowTunnelPort, static_cast<int>(ctx.config.outboundTcpConnectMs), ctx.err));
    if (!socket)
        return 0;
    const auto mode = saved        ? session::SessionMode::SavedReconnect
                      : postRemove ? session::SessionMode::PostRemovePairing
                                   : session::SessionMode::FreshPairing;
    auto config = makeSessionConfig(ctx, mode, targetIp);
    if (postRemove)
        ctx.connection.postRemovePairingSessionActive = true;
    struct PairingScope {
        bool& active;
        bool postRemove;
        ~PairingScope() {
            if (postRemove)
                active = false;
        }
    } pairingScope{.active = ctx.connection.postRemovePairingSessionActive, .postRemove = postRemove};

    AsyncSessionWriter writer(socket.get());
    bool provisionalSaved = false;
    SessionEffects effects{
        .transport = writer,
        .localHost = ctx.config.localHostName,
        .flow = ctx.peerFlow,
        .clipboard = ctx.clipboardState,
        .hid = ctx.hidSwitcher,
        .switchPolicy = switchPolicy,
        .out = ctx.out,
        .err = ctx.err,
        .save =
            [&](const PersistedPeerState& peer) {
                const bool savedPeer = ctx.saveKnownPeerState(peer);
                if (mode == session::SessionMode::FreshPairing)
                    provisionalSaved = savedPeer && peer.valid && !peer.confirmed && peer.peerAddress == targetIp &&
                                       !peer.peerHostName.empty() && peer.settingsCounter == 0;
                return savedPeer;
            },
        .forget =
            [&](const PersistedPeerState& removed) {
                unpairRequested = true;
                forgetSessionPeer(ctx, removed);
            },
        .lifecycle =
            [&](session::SessionEvent::Kind event, const session::SessionSnapshot& state) {
                using Kind = session::SessionEvent::Kind;
                if (event == Kind::PeerUpdated || event == Kind::SettingsFinalized) {
                    ctx.connection.reconnectEnabled = !ctx.config.noReconnect;
                    ctx.connection.savedPeerPresenceEnabled = true;
                    ctx.connection.savedPeerReconnectEnabled =
                        event == Kind::PeerUpdated && !saved ? false : !ctx.config.noReconnect;
                } else if (event == Kind::PairingReplied) {
                    ctx.connection.reconnectEnabled = state.readiness.settingsFinalized() && !ctx.config.noReconnect;
                    ctx.connection.savedPeerPresenceEnabled = state.readiness.settingsFinalized();
                    ctx.connection.savedPeerReconnectEnabled = ctx.connection.reconnectEnabled;
                } else if (event == Kind::OwnerHandshake && saved && state.peer.confirmed) {
                    ctx.connection.savedPeerReconnectEnabled = false;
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
        ctx.peerState = state.peer;
        active.active = state.active;
        ctx.peerFlow.ownership = protocol.ownership();
    };
    const auto start = protocol.begin(session::SessionTime::now());
    if (!start || start.value() != session::SessionProgress::Connected)
        return 0;
    sync();
    ClipboardSessionScope clipboardScope(ctx.clipboardState);

    SessionControlHandler sessionControl{.controlFd = ctx.preSessionControl.controlFd,
                                         .controlEnabled = ctx.preSessionControl.controlEnabled,
                                         .controlInput = ctx.preSessionControl.controlInput,
                                         .dispatcher = ctx.preSessionControl.dispatcher,
                                         .protocol = protocol,
                                         .transport = writer,
                                         .outbound = true,
                                         .unpairRequested = unpairRequested,
                                         .switchPolicy = switchPolicy,
                                         .peerState = ctx.peerState,
                                         .localKeyboardChannel = ctx.localKeyboardChannel,
                                         .keyboardLinkTail = ctx.keyboardLinkTail,
                                         .localHostName = ctx.config.localHostName,
                                         .clipboardState = ctx.clipboardState,
                                         .out = ctx.out};
    const auto began = Clock::now();
    bool freshSettingsTimedOut = false;
    auto importHost = [&] {
        protocol.updateHostState(sessionHostState(ctx, protocol.snapshot().lastSettingsCounter));
        protocol.setEnabled(ctx.preSessionControl.dispatcher.flowServiceEnabled);
    };
    auto control = [&] {
        if (ctx.preSessionControl.controlInput.hasPendingReplies())
            ctx.discovery.drain();
        sessionControl.process();
        importHost();
        sync();
    };
    while (protocol.snapshot().connected && !protocol.snapshot().phaseComplete && !unpairRequested &&
           (ctx.config.runForever || elapsedMs(began) < ctx.config.outboundHandshakeTimeoutMs)) {
        importHost();
        ctx.hidSwitcher.setEnabled(ctx.preSessionControl.dispatcher.flowServiceEnabled && ctx.peerState.enabled);
        if (!serviceClipboardSession(writer, protocol.sessionKeyId(), protocol.sessionKey(), ctx.config.localHostName,
                                     ctx.clipboardState, ctx.err) ||
            !writer.flush())
            break;
        ctx.hidSwitcher.pollOwnership(protocol.ownership(), localFlowSlot(), ctx.err);
        const auto tick = protocol.advance(session::SessionTime::now(), session::TickMode::TransportBusy);
        sync();
        if (!tick || tick.value() != session::SessionProgress::Connected)
            break;
        control();
        if (unpairRequested)
            break;
        if (freshPairingSettingsWaitExpired(mode, protocol.snapshot(), elapsedMs(began))) {
            freshSettingsTimedOut = true;
            active.lastProvisionalContinuation = provisionalSaved && !ctx.config.noReconnect && ctx.peerState.valid &&
                                                 !ctx.peerState.confirmed && ctx.peerState.peerAddress == targetIp;
            ctx.out << "fresh pairing received DeviceConnect but no Settings within " << kFreshPairingSettingsWaitMs
                    << "ms; closing startup tunnel\n";
            break;
        }
        const int maximumWait =
            std::min(static_cast<int>(ctx.config.flowSocketReadMs), ctx.hidSwitcher.ownershipPollMs());
        const int wait = sessionWaitMs(protocol, writer.pending(), maximumWait);
        if (!fdReadable(socket.get(), wait)) {
            static_cast<void>(protocol.advance(session::SessionTime::now(), session::TickMode::TransportIdle));
            sync();
            if (ctx.adState.advertisingActive(ctx.daemonStart))
                ctx.presence.broadcast();
            if (udpReadable())
                ctx.discovery.drain();
            control();
            continue;
        }
        std::array<char, 8192> bytes{};
        const auto count = recv(socket.get(), bytes.data(), bytes.size(), 0);
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            control();
            continue;
        }
        if (count <= 0)
            break;
        const auto result =
            protocol.processInput({bytes.data(), static_cast<std::size_t>(count)}, session::SessionTime::now());
        sync();
        if (!result || result.value() != session::SessionProgress::Connected)
            break;
    }
    const auto frames = static_cast<int>(protocol.snapshot().frames);
    active.lastHandoffCompleted = !freshSettingsTimedOut && protocol.snapshot().readiness.outboundHandoffCompleted(
                                                                ctx.peerState, unpairRequested);
    active.lastPaired =
        session::SessionReadiness::paired(ctx.peerState) && !protocol.snapshot().removed && !unpairRequested;
    ctx.hidSwitcher.cancelPendingSwitches();
    static_cast<void>(writer.flush());
    protocol.close();
    if (saved && !protocol.snapshot().removed && !unpairRequested) {
        ctx.connection.reconnectEnabled = !ctx.config.noReconnect;
        ctx.connection.savedPeerPresenceEnabled = true;
        ctx.connection.savedPeerReconnectEnabled = !ctx.config.noReconnect;
    }
    active.clear();
    return frames;
}

}  // namespace logi::flow::cli
