#include "logi/flow/cli/SessionRuntime.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/DeviceSettingsState.hpp"

#include <algorithm>

namespace logi::flow::cli {

session::SessionConfig makeSessionConfig(const SessionRuntimeContext& context, session::SessionMode mode,
                                         const std::string& address) {
    return {
        .mode = mode,
        .localHostName = context.config.localHostName,
        .localChannel = static_cast<std::uint32_t>(context.config.localChannel),
        .localKeyboardChannel = context.localKeyboardChannel,
        .identity = lib::legacyIdentitySnapshot(),
        .keyboardSerialIdentity = context.keyboardSerialIdentity ? context.keyboardSerialIdentity() : Bytes{},
        .keyboardLinkTail = context.keyboardLinkTail,
        .bootstrapId = context.config.bootstrapKeyId,
        .bootstrapKey = context.config.bootstrapKey,
        .peer = context.peerState,
        .initialOwnership = context.peerFlow.ownership,
        .remoteAddress = address,
        .handshakeTimeout = std::chrono::milliseconds(context.config.outboundHandshakeTimeoutMs),
        .switchRetryInterval = std::chrono::milliseconds(context.config.initiateFlowRetryMs),
        .localSettingsBody = context.deviceSettings ? context.deviceSettings->body() : Bytes{},
    };
}

session::HostStateUpdate sessionHostState(const SessionRuntimeContext& context, std::uint32_t lastSettingsCounter) {
    return {
        .peer = context.peerState,
        .localKeyboardChannel = context.localKeyboardChannel,
        .keyboardLinkTail = context.keyboardLinkTail,
        .keyboardIdentity = lib::configuredKeyboardIdentity(),
        .keyboardSerialIdentity = context.keyboardSerialIdentity ? context.keyboardSerialIdentity() : Bytes{},
        .lastSettingsCounter = lastSettingsCounter,
    };
}

int sessionWaitMs(const session::FlowSession& protocol, bool outputPending, int maximumWaitMs) {
    int wait = outputPending ? std::min(maximumWaitMs, 5) : maximumWaitMs;
    if (const auto deadline = protocol.nextDeadline()) {
        const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(*deadline - Clock::now()).count();
        wait = static_cast<int>(std::clamp<std::int64_t>(remaining, 0, wait));
    }
    return wait;
}

void forgetSessionPeer(SessionRuntimeContext& context, const PersistedPeerState& removed) {
    context.connection.reconnectEnabled = false;
    context.connection.savedPeerPresenceEnabled = false;
    context.connection.savedPeerReconnectEnabled = false;
    context.adState.pairAdvertise = false;
    context.adState.pairOutboundAttempted = false;
    context.adState.pairAdvertiseAfterRemove = false;
    context.adState.pairAdvertiseDiscoveryOnlyUntilMs = 0;
    context.adState.untilMs = 0;
    context.adState.pingedBeaconSources.clear();
    context.connection.advertisePeerAddress.clear();
    context.connection.pendingOutboundPeer.clear();
    context.connection.queuedSavedPeerOutbound = false;
    context.adState.startRemovePendingGuard(elapsedMs(context.daemonStart) + context.config.pairAfterRemoveTimeoutMs,
                                            context.config.removeGuardFile, context.err);
    if (removed.valid) {
        static_cast<void>(removePeerState(context.config.stateFile, removed));
        static_cast<void>(removePeerState(context.config.lastPeerFile, removed));
    }
}

}  // namespace logi::flow::cli
