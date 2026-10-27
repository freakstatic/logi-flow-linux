#include "logi/flow/cli/FlowCli.hpp"

#include "logi/flow/cli/AdvertisingState.hpp"
#include "logi/flow/cli/CliClipboard.hpp"
#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/CliControl.hpp"
#include "logi/flow/cli/CliDevice.hpp"
#include "logi/flow/cli/CliPeers.hpp"
#include "logi/flow/cli/CliServeConfig.hpp"
#include "logi/flow/cli/CliSetup.hpp"
#include "logi/flow/cli/CliUsage.hpp"
#include "logi/flow/cli/ClipboardSyncState.hpp"
#include "logi/flow/cli/ControlDispatcher.hpp"
#include "logi/flow/cli/DiscoveryPolicy.hpp"
#include "logi/flow/cli/DiscoveryProcessor.hpp"
#include "logi/flow/cli/HIDHostSwitcher.hpp"
#include "logi/flow/cli/HidSwitch.hpp"
#include "logi/flow/cli/InboundSessionRunner.hpp"
#include "logi/flow/cli/OutboundHandshakeRunner.hpp"
#include "logi/flow/cli/OutboundQueue.hpp"
#include "logi/flow/cli/OutboundSessionState.hpp"
#include "logi/flow/cli/PeerFlowState.hpp"
#include "logi/flow/cli/PeerMatcher.hpp"
#include "logi/flow/cli/PeerState.hpp"
#include "logi/flow/cli/PreSessionControlHandler.hpp"
#include "logi/flow/cli/PresenceBroadcaster.hpp"
#include "logi/flow/cli/ScanRunner.hpp"
#include "logi/flow/cli/SocketUtil.hpp"
#include "logi/flow/cli/UdpSender.hpp"
#include "logi/flow/lib/FlowProtocol.hpp"

#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <netinet/in.h>
#include <optional>
#include <set>
#include <string>
#include <ctime>

namespace logi::flow::cli {

using logi::flow::lib::clearConfiguredDeviceIdentity;
using logi::flow::lib::makeDeviceIdentityFromUniq;
using logi::flow::lib::readU32BeAt;
using logi::flow::lib::setConfiguredDeviceIdentity;

namespace {

constexpr std::uint16_t kDiscoveryPort = kFlowDiscoveryPort;
constexpr std::uint16_t kPeerDiscoveryPort = kFlowPeerDiscoveryPort;

bool daemonAlreadyRunning(const std::string& bindAddress, int controlPort) {
    if (controlPort <= 0 || controlPort > 65535)
        return false;

    std::ostringstream ignored;
    const std::string host = (bindAddress.empty() || isAnyAddress(bindAddress)) ? "127.0.0.1" : bindAddress;
    UniqueFd fd(connectTcp(host, static_cast<std::uint16_t>(controlPort), 300, ignored));
    if (!fd)
        return false;
    if (!writeAll(fd.get(), "status\n", 300))
        return false;
    if (!fdReadable(fd.get(), 300))
        return false;

    std::array<char, 256> buf{};
    return recv(fd.get(), buf.data(), buf.size(), 0) > 0;
}

int commandServePeer(const Args& args, std::ostream& out, std::ostream& err) {
    if (hasArg(args, "--help") || hasArg(args, "-h")) {
        usage(out);
        return 0;
    }

    auto cfgOpt = parseServeConfig(args, out, err);
    if (!cfgOpt)
        return 2;
    ServeConfig cfg = std::move(*cfgOpt);
    if (!cfg.flowDeviceUniq.empty()) {
        const Bytes configuredIdentity = makeDeviceIdentityFromUniq(cfg.flowDeviceUniq);
        if (!configuredIdentity.empty())
            setConfiguredDeviceIdentity(configuredIdentity);
        else
            clearConfiguredDeviceIdentity();
    } else {
        clearConfiguredDeviceIdentity();
    }

    const std::string& bindAddress = cfg.bindAddress;
    const std::string& peerAddress = cfg.peerAddress;
    const std::string& broadcastAddress = cfg.broadcastAddress;
    const int timeoutMs = cfg.timeoutMs;
    const bool runForever = cfg.runForever;
    const std::string& stateFile = cfg.stateFile;
    const std::string& removeGuardFile = cfg.removeGuardFile;
    const std::string& lastPeerFile = cfg.lastPeerFile;
    PersistedPeerState& peerState = cfg.peerState;
    const bool manualAdvertise = cfg.manualAdvertise;
    const bool noReconnect = cfg.noReconnect;
    bool reconnectEnabled = cfg.reconnectEnabled;
    bool savedPeerPresenceEnabled = cfg.savedPeerPresenceEnabled;
    bool savedPeerReconnectEnabled = cfg.savedPeerReconnectEnabled;
    bool flowServiceEnabled = true;
    const std::string& localHostName = cfg.localHostName;
    int localChannel = cfg.localChannel;
    Bytes configuredKeyboardLinkTail;
    std::uint32_t configuredLocalKeyboardChannel = lib::unsetSettingsKeyboardChannel();
    const int controlPort = cfg.controlPort;
    const std::string& controlBindAddress = cfg.controlBindAddress;
    const Bytes bootstrapKey = hexToBytes(cfg.bootstrapKeyHex);
    const Bytes bootstrapKeyId = hexToBytes(cfg.bootstrapKeyIdHex);

    constexpr std::int64_t kHidSwitchDedupeMs = 10000;
    constexpr std::int64_t kInitialSavedPeerBackdateMs = -30000;
    constexpr std::int64_t kOutboundTcpConnectMs = 3000;
    constexpr std::int64_t kUdpDrainPollMs = 50;
    constexpr std::int64_t kFlowSocketReadMs = 1000;
    constexpr std::int64_t kHidAsyncChangeHostTimeoutMs = 150;
    constexpr std::int64_t kInitiateFlowRetryMs = 75;
    constexpr std::int64_t kOutboundHandshakeTimeoutMs = 15000;
    constexpr std::int64_t kOutboundUdpPollMs = 10;
    constexpr std::int64_t kMainLoopIdleSleepMs = 500;

    auto saveKnownPeerState = [&](const PersistedPeerState& state) {
        if (!savePeerState(stateFile, state)) {
            err << "failed to save peer state " << stateFile << "\n";
            return false;
        }
        // The primary snapshot is authoritative. A diagnostic mirror failure
        // cannot undo that commit, but must not be silently ignored.
        if (!savePeerState(lastPeerFile, state))
            err << "warning: primary peer state saved but diagnostic peer snapshot failed " << lastPeerFile << "\n";
        return true;
    };
    // Resolve the configured keyboard's own local HID host index before opening
    // the tunnel. It need not match the mouse slot, and index zero is valid.
    // Never run this potentially slow probe on the active Flow read loop.
    if (cfg.daemonSettings.keyboardDevice) {
        const auto keyboard = resolveConfiguredKeyboardDevice(cfg.daemonSettings);
        if (keyboard) {
            const auto host = inferFlowChannelFromHidDevice(keyboard->path, 250, nullptr);
            if (host && *host >= 0 && *host <= 3 &&
                cfg.daemonSettings.keyboardDevice->lastKnownFlowChannel != host) {
                cfg.daemonSettings.keyboardDevice->lastKnownFlowChannel = host;
                if (!saveDaemonSettings(defaultDaemonSettingsFilePath(), cfg.daemonSettings))
                    err << "warning: could not persist observed local keyboard host index\n";
            }
        }
    }
    auto applyDaemonDeviceSettings = [&](const DaemonSettings& settings, bool verbose) -> Bytes {
        lib::setConfiguredKeyboardIdentity({});
        if (settings.keyboardDevice.has_value()) {
            const auto& keyboardDevice = settings.keyboardDevice.value();
            const std::string keyboardIdentity =
                !keyboardDevice.uniq.empty() ? keyboardDevice.uniq : keyboardDevice.path;
            configuredLocalKeyboardChannel = keyboardDevice.lastKnownFlowChannel.has_value() &&
                                                      *keyboardDevice.lastKnownFlowChannel >= 0 &&
                                                      *keyboardDevice.lastKnownFlowChannel <= 3
                                                  ? static_cast<std::uint32_t>(*keyboardDevice.lastKnownFlowChannel)
                                                  : lib::unsetSettingsKeyboardChannel();
            configuredKeyboardLinkTail = lib::makeKeyboardLinkTail(keyboardIdentity, "keyboard", 84);
            if (keyboardDevice.protocolDeviceId) {
                auto identity = makeDeviceIdentityFromUniq(keyboardDevice.uniq);
                if (identity.size() == 8) {
                    const auto id = *keyboardDevice.protocolDeviceId;
                    for (unsigned byte = 0; byte < 4; ++byte)
                        identity[byte] = static_cast<char>(id >> (24 - byte * 8));
                    lib::setConfiguredKeyboardIdentity(std::move(identity));
                }
            }
            if (verbose)
                out << "reloaded keyboard device " << keyboardDevice.path << "\n";
            return Bytes("ok keyboard-link enabled\n");
        }

        configuredLocalKeyboardChannel = lib::unsetSettingsKeyboardChannel();
        configuredKeyboardLinkTail.clear();
        if (verbose)
            out << "reloaded keyboard settings: no keyboard configured\n";
        return Bytes("ok keyboard-link disabled\n");
    };
    applyDaemonDeviceSettings(cfg.daemonSettings, false);
    std::function<void()> devicesReloaded;
    auto reloadRuntimeDeviceSettings = [&]() -> Bytes {
        cfg.daemonSettings = loadDaemonSettings(defaultDaemonSettingsFilePath());
        auto result = applyDaemonDeviceSettings(cfg.daemonSettings, true);
        if (devicesReloaded)
            devicesReloaded();
        return result;
    };
    auto observePeerKeyboardIdentity = [&](const Bytes& payload) {
        if (!cfg.daemonSettings.keyboardDevice)
            return;
        const auto identity = payload.size() == 8 ? std::optional(payload) : lib::parseSettingsKeyboardIdentity(payload);
        const auto serial = makeDeviceIdentityFromUniq(cfg.daemonSettings.keyboardDevice->uniq);
        if (!identity || serial.size() != 8 || identity->substr(4) != serial.substr(4))
            return;
        const auto id = readU32BeAt(*identity, 0);
        if (cfg.daemonSettings.keyboardDevice->protocolDeviceId != id) {
            cfg.daemonSettings.keyboardDevice->protocolDeviceId = id;
            if (!saveDaemonSettings(defaultDaemonSettingsFilePath(), cfg.daemonSettings))
                err << "warning: could not persist verified keyboard protocol identity\n";
        }
        lib::setConfiguredKeyboardIdentity(*identity);
    };

    PeerFlowState peerFlow;
    ClipboardSyncState clipboardState;
    std::string error;
    UniqueFd serverFd(createTcpServer(bindAddress, kFlowTunnelPort, err, "Flow TCP"));
    if (!serverFd)
        return 1;
    bool controlEnabled = controlPort > 0;
    UniqueFd controlFd;
    if (controlEnabled) {
        if (daemonAlreadyRunning(controlBindAddress, controlPort)) {
            out << "daemon already running on "
                << ((controlBindAddress.empty() || isAnyAddress(controlBindAddress)) ? "127.0.0.1" : controlBindAddress)
                << ":" << controlPort << "\n";
            return 0;
        }
        controlFd.reset(createTcpServer(controlBindAddress, controlPort, err, "control"));
        if (!controlFd)
            return 1;
    }
    UniqueFd udpFd(createUdpBind(bindAddress, kDiscoveryPort, err, "discovery", true));
    UniqueFd udpPeerFd(createUdpBind(bindAddress, kPeerDiscoveryPort, err, "peer discovery", true));
    const auto localIps = localIpv4Addresses(false);
    out << formatServeConfigBanner(cfg);
    out.flush();
    const auto daemonStart = Clock::now();
    AdvertisingState adState = AdvertisingState::makeInitial(manualAdvertise, removeGuardFile);
    const std::int64_t advertiseForever = AdvertisingState::kForever;
    std::string advertisePeerAddress;
    std::string pendingOutboundPeer;
    bool queuedSavedPeerOutbound = false;
    bool postRemovePairingSessionActive = false;
    std::int64_t lastSavedPeerOutboundMs = kInitialSavedPeerBackdateMs;
    UdpSender udp{.localChannel = localChannel,
                  .bootstrapKeyId = bootstrapKeyId,
                  .bootstrapKey = bootstrapKey,
                  .error = error,
                  .localHostName = localHostName,
                  .broadcastAddress = broadcastAddress};
    PeerMatcher matcher{.peerState = peerState,
                        .reconnectEnabled = reconnectEnabled,
                        .savedPeerPresenceEnabled = savedPeerPresenceEnabled,
                        .savedPeerReconnectEnabled = savedPeerReconnectEnabled};
    DiscoveryPolicy discoveryPolicy{
        .matcher = matcher,
        .adState = adState,
        .peerState = peerState,
        .peerAddress = peerAddress,
        .advertisePeerAddress = advertisePeerAddress,
        .postRemovePairingSessionActive = postRemovePairingSessionActive,
        .daemonStart = daemonStart,
        .out = out,
        .saveKnownPeerState = [&](const logi::flow::cli::PersistedPeerState& s) { return saveKnownPeerState(s); }};
    OutboundSessionState outboundSession;
    OutboundQueue outQueue{.adState = adState,
                           .matcher = matcher,
                           .peerState = peerState,
                           .outboundSessionActive = outboundSession.active,
                           .peerAddress = peerAddress,
                           .removeGuardFile = removeGuardFile,
                           .pendingOutboundPeer = pendingOutboundPeer,
                           .queuedSavedPeerOutbound = queuedSavedPeerOutbound,
                           .lastSavedPeerOutboundMs = lastSavedPeerOutboundMs,
                           .out = out,
                           .daemonStart = daemonStart};
    PresenceBroadcaster presence{adState, daemonStart, udp, peerAddress, advertisePeerAddress, broadcastAddress};

    HIDHostSwitcher hidSwitcher{peerState, cfg.daemonSettings, out, static_cast<int>(kHidAsyncChangeHostTimeoutMs),
                                static_cast<int>(kHidSwitchDedupeMs)};
    devicesReloaded = [&] { hidSwitcher.refreshDeviceSettings(); };
    DiscoveryProcessor discovery{
        .udpFd = udpFd.get(),
        .udpPeerFd = udpPeerFd.get(),
        .bootstrapKeyId = bootstrapKeyId,
        .bootstrapKey = bootstrapKey,
        .localIps = localIps,
        .adState = adState,
        .matcher = matcher,
        .peerState = peerState,
        .udp = udp,
        .outQueue = outQueue,
        .daemonStart = daemonStart,
        .pendingOutboundPeer = pendingOutboundPeer,
        .peerAddress = peerAddress,
        .advertisePeerAddress = advertisePeerAddress,
        .reconnectEnabled = reconnectEnabled,
        .out = out,
        .saveKnownPeerState = [&](const logi::flow::cli::PersistedPeerState& s) { return saveKnownPeerState(s); },
        .refreshPeerAddressFromDiscovery =
            [&](const std::string& a, const std::optional<std::uint32_t>& c, const std::string& h, const char* src) {
                return discoveryPolicy.refreshPeerAddressFromDiscovery(a, c, h, src);
            },
        .shouldAnswerInitiateDiscovery =
            [&](const std::string& a, const std::optional<std::uint32_t>& c, const std::string& h) {
                return discoveryPolicy.shouldAnswerInitiateDiscovery(a, c, h);
            },
        .shouldAnswerBeacon = [&](const std::string& a, const std::optional<std::uint32_t>& c,
                                  const std::string& h) { return discoveryPolicy.shouldAnswerBeacon(a, c, h); }};

    ScanRunner scanRunner{.udpFd = udpFd.get(),
                          .bootstrapKeyId = bootstrapKeyId,
                          .bootstrapKey = bootstrapKey,
                          .error = error,
                          .localIps = localIps,
                          .adState = adState,
                          .daemonStart = daemonStart,
                          .localChannel = localChannel,
                          .broadcastAddress = broadcastAddress,
                          .peerAddress = peerAddress};

    ControlDispatcher dispatcher{
        .peerState = peerState,
        .adState = adState,
        .peerFlow = peerFlow,
        .clipboardState = clipboardState,
        .udp = udp,
        .daemonStart = daemonStart,
        .localChannel = localChannel,
        .removeGuardFile = removeGuardFile,
        .stateFile = stateFile,
        .lastPeerFile = lastPeerFile,
        .peerAddress = peerAddress,
        .broadcastAddress = broadcastAddress,
        .flowServiceEnabled = flowServiceEnabled,
        .savedPeerPresenceEnabled = savedPeerPresenceEnabled,
        .savedPeerReconnectEnabled = savedPeerReconnectEnabled,
        .reconnectEnabled = reconnectEnabled,
        .manualAdvertise = manualAdvertise,
        .noReconnect = noReconnect,
        .advertisePeerAddress = advertisePeerAddress,
        .pendingOutboundPeer = pendingOutboundPeer,
        .queuedSavedPeerOutbound = queuedSavedPeerOutbound,
        .out = out,
        .scanFromDaemon = [&](int scanMs, bool active) { return scanRunner.scan(scanMs, active); },
        .reloadDeviceSettings = reloadRuntimeDeviceSettings,
        .handleDeviceSettings =
             [&](const Args& tokens) {
                 return handleDeviceSettingsCommand(tokens, reloadRuntimeDeviceSettings, out, err);
             },
        .setFlowServiceEnabled = [&](bool enabled) {
            hidSwitcher.setEnabled(enabled && peerState.enabled);
            outboundSession.pendingSwitchRequest.reset();
            outboundSession.pendingInitiateFlow = false;
        }};

    PreSessionControlHandler preSessionControl{
        .controlFd = controlFd.get(),
        .controlEnabled = controlEnabled,
        .outSessionActive = outboundSession.active,
        .outUnpairRequested = outboundSession.unpairRequested,
        .outSessionSockFd = outboundSession.sockFd,
        .outSessionKeyId = outboundSession.sessionKeyId,
        .outSessionKey = outboundSession.sessionKey,
        .readiness = outboundSession.readiness,
        .outPendingInitiateFlow = outboundSession.pendingInitiateFlow,
        .outPendingHidPolicy = outboundSession.pendingHidPolicy,
        .outSessionFrames = outboundSession.frames,
        .outPeerHostName = outboundSession.peerHostName,
        .outPeerChannelKnown = outboundSession.peerChannelKnown,
        .outPeerChannelSt = outboundSession.peerChannel,
        .outPeerKeyboardChannel = outboundSession.peerKeyboardChannel,
        .outLastSettingsCounterSt = outboundSession.lastSettingsCounter,
        .outPendingSwitchRequest = outboundSession.pendingSwitchRequest,
        .peerState = peerState,
        .dispatcher = dispatcher,
        .localChannel = localChannel,
        .localKeyboardChannel = configuredLocalKeyboardChannel,
        .keyboardLinkTail = configuredKeyboardLinkTail,
        .localHostName = localHostName,
        .bootstrapKeyId = bootstrapKeyId,
        .bootstrapKey = bootstrapKey,
        .initiateFlowRetryMs = kInitiateFlowRetryMs,
        .clipboardState = clipboardState,
        .out = out,
        .err = err,
        .saveKnownPeerState = [&](const logi::flow::cli::PersistedPeerState& s) { return saveKnownPeerState(s); },
        .optimisticSwitchToPeerSlot =
            [&](const HidSwitchPolicy& policy) {
                if (outboundSession.peerChannelKnown)
                    hidSwitcher.switchLocalHidToFlowChannel(outboundSession.peerChannel, "outbound local optimistic",
                                                            true, policy);
            }};

    SessionRuntimeContext sessionRuntime{
        .udpFd = udpFd.get(),
        .udpPeerFd = udpPeerFd.get(),
        .peerState = peerState,
        .adState = adState,
        .outboundSession = outboundSession,
        .preSessionControl = preSessionControl,
        .presence = presence,
        .discovery = discovery,
        .peerFlow = peerFlow,
        .hidSwitcher = hidSwitcher,
        .clipboardState = clipboardState,
        .localChannel = localChannel,
        .localKeyboardChannel = configuredLocalKeyboardChannel,
        .keyboardLinkTail = configuredKeyboardLinkTail,
        .reconnectEnabled = reconnectEnabled,
        .savedPeerPresenceEnabled = savedPeerPresenceEnabled,
        .savedPeerReconnectEnabled = savedPeerReconnectEnabled,
        .postRemovePairingSessionActive = postRemovePairingSessionActive,
        .advertisePeerAddress = advertisePeerAddress,
        .pendingOutboundPeer = pendingOutboundPeer,
        .queuedSavedPeerOutbound = queuedSavedPeerOutbound,
        .error = error,
        .runForever = runForever,
        .manualAdvertise = manualAdvertise,
        .noReconnect = noReconnect,
        .localHostName = localHostName,
        .stateFile = stateFile,
        .lastPeerFile = lastPeerFile,
        .removeGuardFile = removeGuardFile,
        .bootstrapKeyId = bootstrapKeyId,
        .bootstrapKey = bootstrapKey,
        .daemonStart = daemonStart,
        .outboundTcpConnectMs = kOutboundTcpConnectMs,
        .flowSocketReadMs = kFlowSocketReadMs,
        .initiateFlowRetryMs = kInitiateFlowRetryMs,
        .outboundHandshakeTimeoutMs = kOutboundHandshakeTimeoutMs,
        .outboundUdpPollMs = kOutboundUdpPollMs,
        .pairAfterRemoveTimeoutMs = kPairAfterRemoveTimeoutMs,
        .out = out,
        .err = err,
        .saveKnownPeerState = [&](const logi::flow::cli::PersistedPeerState& s) { return saveKnownPeerState(s); },
        .observeKeyboardIdentity = observePeerKeyboardIdentity,
        .keyboardSerialIdentity = [&] {
            return cfg.daemonSettings.keyboardDevice
                ? makeDeviceIdentityFromUniq(cfg.daemonSettings.keyboardDevice->uniq) : Bytes{};
        }};
    OutboundHandshakeRunner outboundHandshake{sessionRuntime};

    // Manual advertising gates fresh pairing, not reconnecting a saved peer.
    // Do not depend on Windows initiating TCP in response to passive beacons.
    // Use the existing saved-peer handshake and keep removal/no-reconnect policy.
    if (reconnectEnabled && !peerState.peerAddress.empty() &&
        !adState.removePendingGuardActive(daemonStart, removeGuardFile)) {
        udp.sendBroadcastPresenceTo(peerState.peerAddress);
        outQueue.queueSavedPeerOutbound(peerState.peerAddress, peerState.peerChannel, peerState.peerHostName, "startup");
    }

    while (true) {
        auto loopStart = Clock::now();
        int acceptedSock = -1;
        std::string peerIp;
        std::uint16_t peerPort = 0;
        while ((runForever || elapsedMs(loopStart) < timeoutMs) && acceptedSock < 0) {
            if (!pendingOutboundPeer.empty()) {
                std::string target = pendingOutboundPeer;
                pendingOutboundPeer.clear();
                bool wasPairingAttempt = adState.pairingAdvertiseActive(daemonStart);
                if (wasPairingAttempt)
                    adState.pairOutboundAttempted = true;
                lastSavedPeerOutboundMs = elapsedMs(daemonStart);
                outboundHandshake.run(target);
                queuedSavedPeerOutbound = false;
                if (wasPairingAttempt) {
                    adState.pairAdvertise = false;
                    adState.pairAdvertiseAfterRemove = false;
                    adState.pairAdvertiseDiscoveryOnlyUntilMs = 0;
                    adState.untilMs = 0;
                    advertisePeerAddress.clear();
                    pendingOutboundPeer.clear();
                    if (outboundSession.lastHandoffCompleted) {
                        reconnectEnabled = !noReconnect;
                        savedPeerPresenceEnabled = true;
                        savedPeerReconnectEnabled = !noReconnect;
                        if (!noReconnect && peerState.valid && !peerState.peerAddress.empty()) {
                            pendingOutboundPeer = peerState.peerAddress;
                            queuedSavedPeerOutbound = true;
                            out << "pairing outbound reached owner/heartbeat; stopped advertising; queued immediate "
                                   "saved-peer reconnect to "
                                << peerState.peerAddress << "\n";
                        } else {
                            out << "pairing outbound reached owner/heartbeat; stopped advertising; waiting for peer "
                                   "inbound reconnect\n";
                        }
                    } else if (outboundSession.lastPaired) {
                        reconnectEnabled = !noReconnect;
                        savedPeerPresenceEnabled = true;
                        savedPeerReconnectEnabled = !noReconnect;
                        if (!noReconnect && peerState.valid && !peerState.peerAddress.empty()) {
                            pendingOutboundPeer = peerState.peerAddress;
                            queuedSavedPeerOutbound = true;
                            out << "pairing outbound finalized Settings; kept paired state; queued immediate "
                                   "saved-peer reconnect to "
                                << peerState.peerAddress << "\n";
                        } else {
                            out << "pairing outbound finalized Settings; kept paired state and stopped advertising; "
                                   "waiting for peer inbound reconnect\n";
                        }
                    } else {
                        const PersistedPeerState failedPeerState = peerState;
                        PersistedPeerState resetState;
                        resetState.localHostName = localHostName;
                        resetState.localChannel = static_cast<std::uint32_t>(localChannel);
                        peerState = resetState;
                        reconnectEnabled = false;
                        savedPeerPresenceEnabled = false;
                        savedPeerReconnectEnabled = false;
                        if (failedPeerState.valid && !removePeerState(stateFile, failedPeerState))
                            err << "failed to remove partial peer state " << stateFile << "\n";
                        if (failedPeerState.valid && !removePeerState(lastPeerFile, failedPeerState))
                            err << "failed to remove partial last-peer state " << lastPeerFile << "\n";
                        out << "pairing outbound did not finalize Settings/owner; cleared partial state and stopped "
                               "advertising\n";
                    }
                }
                continue;
            }
            if (adState.advertisingActive(daemonStart))
                presence.broadcast();
            if ((udpFd && fdReadable(udpFd.get(), static_cast<int>(kUdpDrainPollMs))) ||
                (udpPeerFd && fdReadable(udpPeerFd.get(), static_cast<int>(kUdpDrainPollMs))))
                discovery.drain();
            preSessionControl.process();
            if (fdReadable(serverFd.get(), 900))
                acceptedSock = acceptPending(serverFd.get(), &peerIp, &peerPort);
            if (acceptedSock >= 0 &&
                adState.removePendingGuardActive(daemonStart, removeGuardFile) &&
                !adState.pairingAdvertiseActive(daemonStart)) {
                out << "rejected inbound Flow connection from " << peerIp
                    << " during remove-from-flow guard; explicit pairing is required\n";
                UniqueFd rejectedSock(acceptedSock);
                acceptedSock = -1;
            }
            if (acceptedSock >= 0) {
                bool knownPeer = peerState.valid && peerState.peerAddress == peerIp;
                if (!knownPeer) {
                    const auto saved = loadPeerStates(stateFile);
                    knownPeer = std::any_of(saved.peers.begin(), saved.peers.end(), [&](const auto& peer) {
                        return peer.peerAddress == peerIp;
                    });
                }
                const bool pairingWindow = adState.pairingAdvertiseActive(daemonStart) ||
                    (!manualAdvertise && !peerState.valid && adState.advertisingActive(daemonStart));
                const bool requestedAddress = (peerAddress.empty() || peerAddress == peerIp) &&
                    (advertisePeerAddress.empty() || advertisePeerAddress == peerIp);
                if (!knownPeer && !(pairingWindow && requestedAddress)) {
                    out << "rejected unknown inbound Flow peer " << peerIp << "; explicit pairing is required\n";
                    UniqueFd rejectedSock(acceptedSock);
                    acceptedSock = -1;
                }
            }
        }
        if (acceptedSock < 0) {
            err << "no TCP peer connected\n";
            return 1;
        }
        UniqueFd sessionSock(acceptedSock);
        int sock = sessionSock.get();
        // recv must not block control-port servicing.
        fcntl(sock, F_SETFL, fcntl(sock, F_GETFL, 0) | O_NONBLOCK);
        out << "accepted " << peerIp << ":" << peerPort << "\n";
        const auto session = runInboundSession(sessionRuntime, sock, peerIp, loopStart, timeoutMs);
        const int sessionFrames = session.frames;
        const bool unpairRequested = session.unpairRequested;
        out << "serve-peer finished sessionFrames=" << sessionFrames << " socketState=" << (session.connected ? 1 : 0)
            << " error=" << strerror(errno) << "\n";
        int result = sessionFrames > 0 ? 0 : 3;
        adState.pingedBeaconSources.clear();
        out << "cleared adState.pingedBeaconSources for reconnect\n";
        if (!runForever) {
            return result;
        }
        if (!unpairRequested && sessionFrames > 0 && peerState.valid)
            outboundHandshake.run(peerIp);
        else
            out << "skipped post-session outbound handshake after unpair/removal\n";
        if (runForever && !manualAdvertise && !unpairRequested && !adState.advertisingActive(daemonStart)) {
            adState.untilMs = advertiseForever;
            adState.pairAdvertise = false;
        }
        out << "waiting for reconnect\n";
        sleepMs(static_cast<int>(kMainLoopIdleSleepMs));
    }
}
}  // namespace

int runCli(int argc, char** argv) {
    Args args;
    for (int i = 0; i < argc; ++i) {
        args.emplace_back(argv[i]);
    }

    if (args.size() >= 3 && args[1] == "--help") {
        if (!usageForTopic(args[2], std::cout)) {
            std::cerr << "unknown help topic: " << args[2] << "\n";
            usage(std::cerr);
            return 2;
        }
        return 0;
    }
    if (args.size() < 2 || args[1] == "--help" || args[1] == "-h") {
        usage(std::cout);
        return args.size() < 2 ? 2 : 0;
    }

    const std::string command = args[1];
    Args rest(args.begin() + 2, args.end());
    if (command == "help") {
        if (rest.empty()) {
            usage(std::cout);
            return 0;
        }
        if (!usageForTopic(rest.front(), std::cout)) {
            std::cerr << "unknown help topic: " << rest.front() << "\n";
            usage(std::cerr);
            return 2;
        }
        return 0;
    }

    if (command == "setup") {
        bool startDaemon = false;
        const int result = commandSetup(rest, std::cout, std::cerr, &startDaemon);
        if (result != 0)
            return result;
        if (hasArg(rest, "--dry-run"))
            return 0;

        Bytes status;
        const bool daemonAlreadyRunning = queryControlStatus("127.0.0.1", 59900, &status);
        if (daemonAlreadyRunning) {
            std::cout << "A daemon is already reachable on 127.0.0.1:59900. Restart it to apply any changed settings.\n";
            return 0;
        }
        if (!startDaemon) {
            std::cout << "To start the daemon later, run: logi-flow-cli daemon\n";
            return 0;
        }
        std::cout << "Starting daemon in the foreground; press Ctrl-C to stop it.\n";
        Args daemonArgs{"--forever", "--control-port", "59900", "--manual-advertise"};
        return commandServePeer(daemonArgs, std::cout, std::cerr);
    }

    if (command == "status")
        return commandStatus(rest, std::cout, std::cerr);

    if (command == "scan") {
        return commandScan(rest, std::cout, std::cerr);
    }

    if (command == "pair") {
        return commandPair(rest, std::cout, std::cerr);
    }

    if (command == "serve-peer") {
        return commandServePeer(rest, std::cout, std::cerr);
    }

    if (command == "daemon") {
        Args daemonArgs = rest;
        if (rejectRemovedLocalChannel(daemonArgs, std::cerr)) {
            return 2;
        }

        if (!hasArg(daemonArgs, "--forever")) {
            daemonArgs.emplace_back("--forever");
        }

        if (argValue(daemonArgs, "--control-port").empty()) {
            daemonArgs.emplace_back("--control-port");
            daemonArgs.emplace_back("59900");
        }
        if (!hasArg(daemonArgs, "--auto-advertise") && !hasArg(daemonArgs, "--manual-advertise")) {
            daemonArgs.emplace_back("--manual-advertise");
        }

        removeAll(&daemonArgs, "--auto-advertise");
        return commandServePeer(daemonArgs, std::cout, std::cerr);
    }

    if (command == "control") {
        return commandControl(rest, std::cout, std::cerr);
    }

    if (command == "clipboard") {
        return commandClipboard(rest, std::cout, std::cerr);
    }

    if (command == "device") {
        return commandDevice(rest, std::cout, std::cerr);
    }

    if (command == "hid-list") {
        return commandHidList(rest, std::cout, std::cerr);
    }

    if (command == "hid-switch") {
        return commandHidSwitch(rest, std::cout, std::cerr);
    }

    std::cerr << "unknown command: " << command << "\n";
    usage(std::cerr);
    return 2;
}

}  // namespace logi::flow::cli
