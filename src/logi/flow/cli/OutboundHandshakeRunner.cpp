#include "logi/flow/cli/OutboundHandshakeRunner.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/CliServeConfig.hpp"
#include "logi/flow/cli/ClipboardSession.hpp"
#include "logi/flow/cli/ClipboardSessionScope.hpp"
#include "logi/flow/cli/SessionEffects.hpp"
#include "logi/flow/cli/SocketUtil.hpp"
#include "logi/flow/session/FlowSession.hpp"

#include <sys/socket.h>

#include <algorithm>
#include <array>
#include <cerrno>

namespace logi::flow::cli {

std::uint32_t OutboundHandshakeRunner::localFlowSlot() const noexcept {
    return lib::flowSlotFromLocalChannel(static_cast<std::uint32_t>(context_.localChannel));
}

bool OutboundHandshakeRunner::udpReadable() const {
    return (context_.udpFd >= 0 && fdReadable(context_.udpFd, static_cast<int>(context_.outboundUdpPollMs))) ||
           (context_.udpPeerFd >= 0 && fdReadable(context_.udpPeerFd, static_cast<int>(context_.outboundUdpPollMs)));
}

int OutboundHandshakeRunner::run(const std::string& targetIp) {
    auto& ctx = context_;
    auto& active = ctx.outboundSession;
    const bool saved = ctx.peerState.valid && !ctx.adState.pairingAdvertiseActive(ctx.daemonStart) &&
                       targetIp == ctx.peerState.peerAddress;
    const bool postRemove = ctx.adState.pairingAdvertiseActive(ctx.daemonStart) && ctx.adState.pairAdvertiseAfterRemove;
    active.clear();
    active.lastPaired = false;
    active.lastHandoffCompleted = false;
    ctx.hidSwitcher.cancelPendingSwitches();
    ctx.hidSwitcher.setPeerKeyboardChannel(lib::unsetSettingsKeyboardChannel());
    ctx.out << "trying outbound connection to " << targetIp << ':' << kFlowTunnelPort << '\n';
    UniqueFd socket(connectTcp(targetIp, kFlowTunnelPort, static_cast<int>(ctx.outboundTcpConnectMs), ctx.err));
    if (!socket)
        return 0;
    const auto mode = saved        ? session::SessionMode::SavedReconnect
                      : postRemove ? session::SessionMode::PostRemovePairing
                                   : session::SessionMode::FreshPairing;
    auto config = makeSessionConfig(ctx, mode, targetIp);
    if (postRemove)
        ctx.postRemovePairingSessionActive = true;
    struct PairingScope {
        bool& active;
        bool postRemove;
        ~PairingScope() {
            if (postRemove)
                active = false;
        }
    } pairingScope{.active = ctx.postRemovePairingSessionActive, .postRemove = postRemove};

    SessionEffects effects{
        .socket = socket.get(),
        .localHost = ctx.localHostName,
        .flow = ctx.peerFlow,
        .clipboard = ctx.clipboardState,
        .hid = ctx.hidSwitcher,
        .switchPolicy = active.pendingHidPolicy,
        .out = ctx.out,
        .err = ctx.err,
        .save = ctx.saveKnownPeerState,
        .forget =
            [&](const PersistedPeerState& removed) {
                active.unpairRequested = true;
                forgetSessionPeer(ctx, removed);
            },
        .lifecycle =
            [&](session::SessionEvent::Kind event, const session::SessionSnapshot& state) {
                using Kind = session::SessionEvent::Kind;
                if (event == Kind::PeerUpdated || event == Kind::SettingsFinalized) {
                    ctx.reconnectEnabled = !ctx.noReconnect;
                    ctx.savedPeerPresenceEnabled = true;
                    ctx.savedPeerReconnectEnabled = event == Kind::PeerUpdated && !saved ? false : !ctx.noReconnect;
                } else if (event == Kind::PairingReplied) {
                    ctx.reconnectEnabled = state.readiness.settingsFinalized() && !ctx.noReconnect;
                    ctx.savedPeerPresenceEnabled = state.readiness.settingsFinalized();
                    ctx.savedPeerReconnectEnabled = ctx.reconnectEnabled;
                } else if (event == Kind::OwnerHandshake && saved && state.peer.confirmed) {
                    ctx.savedPeerReconnectEnabled = false;
                }
            },
        .learnKeyboard = ctx.observeKeyboardIdentity,
        .switchSignal = [&] { active.pendingSwitchRequest.reset(); },
    };
    session::FlowSession protocol(std::move(config), [&](const auto& action) { return effects(action); });
    effects.protocol = &protocol;
    auto sync = [&] {
        const auto& state = protocol.snapshot();
        ctx.peerState = state.peer;
        active.active = state.active;
        active.sockFd = socket.get();
        active.sessionKeyId = protocol.sessionKeyId();
        active.sessionKey = protocol.sessionKey();
        active.peerHostName = state.peerHostName;
        active.peerChannelKnown = state.peerChannelKnown;
        active.peerChannel = state.peerChannel;
        active.peerKeyboardChannel = state.peerKeyboardChannel;
        active.frames = static_cast<int>(state.frames);
        active.lastSettingsCounter = state.lastSettingsCounter;
        active.readiness = state.readiness;
        active.pendingInitiateFlow = state.localSwitchPending;
        ctx.peerFlow.ownership = protocol.ownership();
    };
    const auto start = protocol.start(session::SessionTime::now());
    if (!start || !start.value())
        return 0;
    sync();
    AsyncSessionWriter writer(socket.get());
    ClipboardSessionScope clipboardScope(ctx.clipboardState);

    auto previousSwitch = std::move(ctx.preSessionControl.requestSwitch);
    struct Restore {
        decltype(ctx.preSessionControl.requestSwitch)& target;
        decltype(previousSwitch) previous;
        session::FlowSession*& binding;
        session::FlowSession* previousBinding;
        ~Restore() {
            target = std::move(previous);
            binding = previousBinding;
        }
    } restore{
        .target = ctx.preSessionControl.requestSwitch,
        .previous = std::move(previousSwitch),
        .binding = ctx.preSessionControl.protocol,
        .previousBinding = ctx.preSessionControl.protocol,
    };
    ctx.preSessionControl.protocol = &protocol;
    ctx.preSessionControl.requestSwitch = [&](const session::SwitchRequest& request, const HidSwitchPolicy& policy) {
        active.pendingHidPolicy = policy;
        const bool queued = !protocol.snapshot().readiness.ownerHandshakeObserved();
        const auto result = protocol.requestSwitch(request, session::SessionTime::now());
        sync();
        if (!result || !result.value())
            return Bytes("error failed to send InitiateFlowPacket\n");
        return Bytes(queued ? "ok switch queued; waiting for peer owner/heartbeat\n" : "ok switch requested\n");
    };
    const auto began = Clock::now();
    auto importHost = [&] {
        protocol.updateHostState(sessionHostState(ctx, active.lastSettingsCounter));
        protocol.setEnabled(ctx.preSessionControl.dispatcher.flowServiceEnabled);
    };
    auto control = [&] {
        ctx.preSessionControl.process();
        importHost();
    };
    while (protocol.snapshot().connected && !protocol.snapshot().phaseComplete && !active.unpairRequested &&
           (ctx.runForever || elapsedMs(began) < ctx.outboundHandshakeTimeoutMs)) {
        importHost();
        ctx.hidSwitcher.setEnabled(ctx.preSessionControl.dispatcher.flowServiceEnabled && ctx.peerState.enabled);
        if (!serviceClipboardSession(socket.get(), protocol.sessionKeyId(), protocol.sessionKey(), ctx.localHostName,
                                     ctx.clipboardState, ctx.err) ||
            !writer.flush())
            break;
        ctx.hidSwitcher.pollOwnership(protocol.ownership(), localFlowSlot(), ctx.err);
        const auto tick = protocol.tick(session::SessionTime::now(), session::TickMode::TransportBusy);
        sync();
        if (!tick || !tick.value())
            break;
        control();
        if (active.unpairRequested)
            break;
        if (active.pendingSwitchRequest) {
            const auto request = *active.pendingSwitchRequest;
            active.pendingHidPolicy = request.hidPolicy;
            static_cast<void>(protocol.requestSwitch(
                {
                    .direction = request.direction,
                    .position = request.position,
                    .count = request.count,
                    .adaptiveRetry = request.adaptiveRetry,
                    .suppressOptimisticSwitch = request.suppressOptimisticSwitch,
                    .notBefore = request.notBefore,
                },
                session::SessionTime::now()));
            active.pendingSwitchRequest.reset();
            sync();
        }
        const int maximumWait = std::min(static_cast<int>(ctx.flowSocketReadMs), ctx.hidSwitcher.ownershipPollMs());
        const int wait = sessionWaitMs(protocol, writer.pending(), maximumWait);
        if (!fdReadable(socket.get(), wait)) {
            static_cast<void>(protocol.tick(session::SessionTime::now(), session::TickMode::TransportIdle));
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
            protocol.receive({bytes.data(), static_cast<std::size_t>(count)}, session::SessionTime::now());
        sync();
        if (!result || !result.value())
            break;
    }
    const auto frames = static_cast<int>(protocol.snapshot().frames);
    active.lastHandoffCompleted =
        protocol.snapshot().readiness.outboundHandoffCompleted(ctx.peerState, active.unpairRequested);
    active.lastPaired =
        SessionReadiness::paired(ctx.peerState) && !protocol.snapshot().removed && !active.unpairRequested;
    ctx.hidSwitcher.cancelPendingSwitches();
    static_cast<void>(writer.flush());
    protocol.close();
    if (saved && !protocol.snapshot().removed && !active.unpairRequested) {
        ctx.reconnectEnabled = !ctx.noReconnect;
        ctx.savedPeerPresenceEnabled = true;
        ctx.savedPeerReconnectEnabled = !ctx.noReconnect;
    }
    active.clear();
    return frames;
}

}  // namespace logi::flow::cli
