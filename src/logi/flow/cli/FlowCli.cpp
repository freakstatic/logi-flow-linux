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
#include "logi/flow/cli/ClipboardSession.hpp"
#include "logi/flow/cli/ClipboardSyncState.hpp"
#include "logi/flow/cli/ControlDispatcher.hpp"
#include "logi/flow/cli/DiscoveryPolicy.hpp"
#include "logi/flow/cli/DiscoveryProcessor.hpp"
#include "logi/flow/cli/HIDHostSwitcher.hpp"
#include "logi/flow/cli/HidSwitch.hpp"
#include "logi/flow/cli/OutboundHandshakeRunner.hpp"
#include "logi/flow/cli/OutboundQueue.hpp"
#include "logi/flow/cli/OutboundSessionState.hpp"
#include "logi/flow/cli/PeerFlowState.hpp"
#include "logi/flow/cli/PeerMatcher.hpp"
#include "logi/flow/cli/PeerState.hpp"
#include "logi/flow/cli/PreSessionControlHandler.hpp"
#include "logi/flow/cli/PresenceBroadcaster.hpp"
#include "logi/flow/cli/ScanRunner.hpp"
#include "logi/flow/cli/SessionControlHandler.hpp"
#include "logi/flow/cli/SocketUtil.hpp"
#include "logi/flow/cli/UdpSender.hpp"
#include "logi/flow/lib/FlowProtocol.hpp"
#include "logi/flow/lib/MarconiCrypto.hpp"
#include "logi/flow/lib/PlaintextPacket.hpp"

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
#include <time.h>

namespace logi::flow::cli {

using logi::flow::lib::analyzeSettingsReplyPlan;
using logi::flow::lib::classifyClipboardPacket;
using logi::flow::lib::clearConfiguredDeviceIdentity;
using logi::flow::lib::decryptAesGcm;
using logi::flow::lib::decryptInnerDeviceData;
using logi::flow::lib::extractDeviceDataSettingsTail;
using logi::flow::lib::flowSlotFromLocalChannel;
using logi::flow::lib::makeDeviceIdentityFromUniq;
using logi::flow::lib::makeGlobalSetOwnerFrame;
using logi::flow::lib::makeHeartbeatEchoFrame;
using logi::flow::lib::makeHeartbeatFrame;
using logi::flow::lib::makeInitiateFlowDeviceDataFrame;
using logi::flow::lib::makePeerServerHelloMaterial;
using logi::flow::lib::makeServerConnectDeviceDataFrame;
using logi::flow::lib::makeServerHelloFrame;
using logi::flow::lib::makeSetCurrentHostDeviceDataFrame;
using logi::flow::lib::makeSettingsDeviceDataFrameFromTemplateRows;
using logi::flow::lib::parseDeviceConnectPayload;
using logi::flow::lib::parseGlobalDataPayload;
using logi::flow::lib::parseMarconiFrame;
using logi::flow::lib::parsePlaintextFarsPacket;
using logi::flow::lib::parseSettingsRows;
using logi::flow::lib::readU32BeAt;
using logi::flow::lib::setConfiguredDeviceIdentity;
using logi::flow::lib::settingsCounterFromPayload;
using logi::flow::lib::takeOneFrame;

namespace {

// Local aliases — the canonical kFlowDiscoveryPort / kFlowPeerDiscoveryPort
// constants now live in src/logi/flow/cli/CliServeConfig.hpp, alongside
// kFlowTunnelPort.  The session runtime below uses these names a
// dozen times; the alias keeps every reference one token shorter
// while making the canonical source obvious.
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

    // All of the option parsing + validation that used to live inline
    // here is now in parseServeConfig().  The rest of this function is
    // the session state machine, which still owns every handle and
    // counter — it just doesn't have to do the parse dance first.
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

    // Aliases — the rest of this function uses the original short names
    // so we don't churn every reference below.  These are the only
    // values the parse result contributed; everything past this point
    // is local to the session runtime.
    //
    // The runtime reassigns reconnectEnabled, the savedPeer*Enabled
    // flags, and localChannel, so they get a non-const copy rather
    // than a const reference.  Everything else is read-only after
    // the parse step.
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

    // Daemon-local timeouts (ms).  Named so the magic numbers don't
    // float around the function.
    constexpr std::int64_t kHidSwitchDedupeMs = 10000;            // suppress duplicate HID ChangeHost
    constexpr std::int64_t kPairAfterRemoveTimeoutMs = 30000;     // post-remove guard window
    constexpr std::int64_t kInitialSavedPeerBackdateMs = -30000;  // boot offset for lastSavedPeer
    constexpr std::int64_t kOutboundTcpConnectMs = 3000;          // TCP connect timeout to peer
    constexpr std::int64_t kUdpDrainPollMs = 50;                  // drainDiscovery UDP poll
    constexpr std::int64_t kFlowSocketReadMs = 1000;              // main flow-tunnel read poll
    constexpr std::int64_t kHidAsyncChangeHostTimeoutMs = 150;    // async HID ChangeHost per-device timeout
    constexpr std::int64_t kInitiateFlowRetryMs = 75;             // retry one local InitiateFlow if peer ack lags
    constexpr std::int64_t kOutboundHandshakeTimeoutMs =
        15000;                                          // max time to complete the outbound handshake before giving up
    constexpr std::int64_t kOutboundUdpPollMs = 10;     // quick UDP drain in the outbound-socket inner loop
    constexpr std::int64_t kMainLoopIdleSleepMs = 500;  // sleep when there is nothing to do

    // Snapshots the current peerState to both the main state file and
    // the "last-peer" forensic file when the session updates pairing.
    // Captures stateFile and lastPeerFile by reference.
    auto saveKnownPeerState = [&](const PersistedPeerState& state) {
        const bool ok = savePeerState(stateFile, state);
        if (ok)
            (void)savePeerState(lastPeerFile, state);
        return ok;
    };
    auto applyDaemonDeviceSettings = [&](const DaemonSettings& settings, bool verbose) -> Bytes {
        if (settings.keyboardDevice.has_value()) {
            const auto& keyboardDevice = settings.keyboardDevice.value();
            const std::string keyboardIdentity =
                !keyboardDevice.uniq.empty() ? keyboardDevice.uniq : keyboardDevice.path;
            configuredLocalKeyboardChannel = lib::defaultSettingsKeyboardChannel(std::uint32_t(localChannel));
            configuredKeyboardLinkTail = lib::makeKeyboardLinkTail(keyboardIdentity, "keyboard", 84);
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
    auto reloadRuntimeDeviceSettings = [&]() -> Bytes {
        cfg.daemonSettings = loadDaemonSettings(defaultDaemonSettingsFilePath());
        return applyDaemonDeviceSettings(cfg.daemonSettings, true);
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
    // Advertising window + pairing sub-state.  See AdvertisingState.hpp.
    AdvertisingState adState = AdvertisingState::makeInitial(manualAdvertise, removeGuardFile);
    const std::int64_t advertiseForever = AdvertisingState::kForever;
    std::string advertisePeerAddress;
    std::string pendingOutboundPeer;
    bool queuedSavedPeerOutbound = false;
    bool postRemovePairingSessionActive = false;
    std::int64_t lastSavedPeerOutboundMs = kInitialSavedPeerBackdateMs;
    auto localFlowSlot = [&]() { return flowSlotFromLocalChannel(std::uint32_t(localChannel)); };
    // UDP packet sender for discovery, beacon, ping, and presence frames.
    UdpSender udp{.localChannel = localChannel,
                  .bootstrapKeyId = bootstrapKeyId,
                  .bootstrapKey = bootstrapKey,
                  .error = error,
                  .localHostName = localHostName,
                  .broadcastAddress = broadcastAddress};
    // Predicate cluster: "does this (address, channel, hostName) match our
    // persisted saved peer?"  See PeerMatcher.hpp.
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
    // Decides when to queue a TCP outbound handshake (saved-peer
    // reconnect or pairing cycle) based on the current session
    // state.  See OutboundQueue.hpp.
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
    // Sends presence to configured peers while the advertising window is active.
    PresenceBroadcaster presence{adState, daemonStart, udp, peerAddress, advertisePeerAddress, broadcastAddress};

    // Logs the latest peer InitiateFlow into peerFlow.
    // Bridges inbound "SetCurrentHost" frames from the peer to the
    // local HID++ ChangeHost call.  Owns the dedup state and the
    // per-device worker-thread spawn.  See HIDHostSwitcher.hpp.
    HIDHostSwitcher hidSwitcher{peerState, cfg.daemonSettings, out, int(kHidAsyncChangeHostTimeoutMs),
                                int(kHidSwitchDedupeMs)};
    // Drains both UDP discovery ports and dispatches discovery/beacon/ping events.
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

    // Daemon-side UDP peer scan, called by the control "scan" sub-command.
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

    // Control-plane command dispatcher.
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
            }};

    // Dispatches control requests accepted before an inbound session exists.
    PreSessionControlHandler preSessionControl{
        .controlFd = controlFd.get(),
        .controlEnabled = controlEnabled,
        .outSessionActive = outboundSession.active,
        .outSessionSockFd = outboundSession.sockFd,
        .outSessionKeyId = outboundSession.sessionKeyId,
        .outSessionKey = outboundSession.sessionKey,
        .outSwitchReady = outboundSession.switchReady,
        .outSessionFrames = outboundSession.frames,
        .outPeerHostName = outboundSession.peerHostName,
        .outPeerChannelKnown = outboundSession.peerChannelKnown,
        .outPeerChannelSt = outboundSession.peerChannel,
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
            [&]() {
                if (outboundSession.peerChannelKnown)
                    hidSwitcher.switchLocalHidToFlowChannel(outboundSession.peerChannel, "outbound local optimistic",
                                                            true);
            }};

    OutboundHandshakeContext outboundHandshakeContext{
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
        .error = error,
        .runForever = runForever,
        .manualAdvertise = manualAdvertise,
        .noReconnect = noReconnect,
        .localHostName = localHostName,
        .stateFile = stateFile,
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
        .saveKnownPeerState = [&](const logi::flow::cli::PersistedPeerState& s) { return saveKnownPeerState(s); }};
    OutboundHandshakeRunner outboundHandshake{outboundHandshakeContext};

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
                    if (outboundSession.lastReady) {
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
                        peerState.valid = false;
                        reconnectEnabled = false;
                        savedPeerPresenceEnabled = false;
                        savedPeerReconnectEnabled = false;
                        if (failedPeerState.valid && !removePeerState(stateFile, failedPeerState))
                            err << "failed to remove partial peer state " << stateFile << "\n";
                        out << "pairing outbound did not finalize Settings/owner; cleared partial state and stopped "
                               "advertising\n";
                    }
                }
                continue;
            }
            if (adState.advertisingActive(daemonStart))
                presence.broadcast();
            if ((udpFd && fdReadable(udpFd.get(), int(kUdpDrainPollMs))) ||
                (udpPeerFd && fdReadable(udpPeerFd.get(), int(kUdpDrainPollMs))))
                discovery.drain();
            preSessionControl.process();
            if (fdReadable(serverFd.get(), 900))
                acceptedSock = acceptPending(serverFd.get(), &peerIp, &peerPort);
        }
        if (acceptedSock < 0) {
            err << "no TCP peer connected\n";
            return 1;
        }
        UniqueFd sessionSock(acceptedSock);
        int sock = sessionSock.get();
        // Set the session socket to non-blocking so the main loop can
        // process control port connections (device add/remove, etc.)
        // while waiting for Flow session data.  Without this, recv(sock)
        // blocks and the control handler never runs during an active
        // session, making the UI's device commands time out.
        fcntl(sock, F_SETFL, fcntl(sock, F_GETFL, 0) | O_NONBLOCK);
        out << "accepted " << peerIp << ":" << peerPort << "\n";
        Bytes buffer;
        Bytes sessionKeyId;
        Bytes sessionKey;
        Bytes serverHelloBody;
        Bytes serverPublicKey;
        bool sentServerConnect = false;
        bool sentSettings = false;
        bool sentSetCurrent = false;
        bool sentGlobalOwner = false;
        bool connected = true;
        std::string peerHostName =
            (peerState.valid && !peerState.peerHostName.empty()) ? peerState.peerHostName : std::string{};
        bool peerChannelKnown = false;
        std::uint32_t peerChannel = 0;
        std::uint32_t lastSettingsCounter = 0;
        int sessionFrames = 0;
        bool pendingLocalInitiateFlow = false;
        struct PendingLocalSwitchRetry {
            std::uint32_t direction = 0;
            float position = 0.55f;
            logi::flow::cli::Clock::time_point dueAt{};
        };
        std::optional<PendingLocalSwitchRetry> pendingLocalSwitchRetry;
        auto sendInitiateFlowFrame = [&](std::uint32_t direction, float position, const char* errorPrefix) {
            Bytes response = makeInitiateFlowDeviceDataFrame(localFlowSlot(), direction, position, bootstrapKeyId,
                                                             bootstrapKey, sessionKeyId, sessionKey, &error);
            if (response.empty()) {
                err << errorPrefix << " build/encrypt failed: " << error << "\n";
                return false;
            }
            if (!writeAll(sock, response)) {
                err << errorPrefix << " write failed\n";
                return false;
            }
            return true;
        };
        auto sendInitiateFlowCommand = [&](std::uint32_t direction, float position, int count, bool adaptiveRetry,
                                           std::string* message) {
            if (sessionKeyId.empty() || sessionKey.empty() || !connected) {
                if (message)
                    *message = "no active Flow session";
                return false;
            }
            count = std::clamp(count, 1, 10);
            pendingLocalSwitchRetry.reset();
            for (int i = 0; i < count; ++i) {
                const char* errorPrefix = (i == 0) ? "InitiateFlowPacket" : "InitiateFlowPacket retry";
                if (!sendInitiateFlowFrame(direction, position, errorPrefix)) {
                    if (message)
                        *message = std::string("failed to send ") + errorPrefix;
                    return false;
                }
                if (i == 0 && peerChannelKnown)
                    hidSwitcher.switchLocalHidToFlowChannel(peerChannel, "local optimistic", true);
                if (adaptiveRetry)
                    break;
            }
            pendingLocalInitiateFlow = true;
            if (adaptiveRetry) {
                pendingLocalSwitchRetry =
                    PendingLocalSwitchRetry{.direction = direction,
                                            .position = position,
                                            .dueAt = Clock::now() + std::chrono::milliseconds(kInitiateFlowRetryMs)};
            }
            if (message)
                *message = "sent InitiateFlowPacket direction=" + std::to_string(direction) +
                           " pos=" + fmtFloat(position) + " count=" + std::to_string(count) +
                           (adaptiveRetry ? " adaptive-retry=1" : "") + " channel=" + std::to_string(localFlowSlot());
            return true;
        };
        // In-session counterpart to PreSessionControlHandler.
        SessionControlHandler sessionControl{
            .controlFd = controlFd.get(),
            .controlEnabled = controlEnabled,
            .connected = connected,
            .peerHostName = peerHostName,
            .peerChannelKnown = peerChannelKnown,
            .peerChannel = peerChannel,
            .sessionFrames = sessionFrames,
            .sessionKeyId = sessionKeyId,
            .sessionKey = sessionKey,
            .sock = sock,
            .peerState = peerState,
            .lastSettingsCounter = lastSettingsCounter,
            .localChannel = localChannel,
            .localKeyboardChannel = configuredLocalKeyboardChannel,
            .keyboardLinkTail = configuredKeyboardLinkTail,
            .localHostName = localHostName,
            .bootstrapKeyId = bootstrapKeyId,
            .bootstrapKey = bootstrapKey,
            .clipboardState = clipboardState,
            .dispatcher = dispatcher,
            .out = out,
            .saveKnownPeerState = [&](const logi::flow::cli::PersistedPeerState& s) { return saveKnownPeerState(s); },
            .sendInitiateFlowCommand = [&](std::uint32_t d, float p, int c, bool adaptive,
                                           std::string* m) { return sendInitiateFlowCommand(d, p, c, adaptive, m); }};

        std::uint8_t heartbeatCounter = 0;
        auto lastHeartbeatTime = Clock::now();
        while ((runForever || elapsedMs(loopStart) < timeoutMs) && connected) {
            sessionControl.process();
            int flowWaitMs = int(kFlowSocketReadMs);
            if (pendingLocalSwitchRetry.has_value()) {
                const auto remaining =
                    std::chrono::duration_cast<std::chrono::milliseconds>(pendingLocalSwitchRetry->dueAt - Clock::now())
                        .count();
                flowWaitMs = std::max(0, std::min(flowWaitMs, int(remaining)));
            }
            if (!fdReadable(sock, flowWaitMs)) {
                if (pendingLocalSwitchRetry.has_value() && Clock::now() >= pendingLocalSwitchRetry->dueAt &&
                    pendingLocalInitiateFlow) {
                    const auto retry = pendingLocalSwitchRetry.value();
                    if (sendInitiateFlowFrame(retry.direction, retry.position, "adaptive InitiateFlow retry"))
                        out << "sent adaptive InitiateFlow retry direction=" << retry.direction
                            << " pos=" << fmtFloat(retry.position) << "\n";
                    pendingLocalSwitchRetry.reset();
                }
                if (adState.advertisingActive(daemonStart))
                    presence.broadcast();
                if ((udpFd && fdReadable(udpFd.get(), int(kOutboundUdpPollMs))) ||
                    (udpPeerFd && fdReadable(udpPeerFd.get(), int(kOutboundUdpPollMs))))
                    discovery.drain();
                if (!sessionKeyId.empty() && elapsedMs(lastHeartbeatTime) >= 15000) {
                    const std::uint8_t sentCounter = heartbeatCounter++;
                    const Bytes hbFrame = makeHeartbeatFrame(sentCounter, sessionKeyId, sessionKey, &error);
                    if (!hbFrame.empty() && writeAll(sock, hbFrame))
                        out << "sent HeartbeatPacket counter=" << int(sentCounter) << "\n";
                    lastHeartbeatTime = Clock::now();
                }
                sessionControl.process();
                continue;
            }
            std::array<char, 8192> buf{};
            ssize_t n = recv(sock, buf.data(), buf.size(), 0);
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                sessionControl.process();
                // The session socket is non-blocking, so we need a short
                // sleep to avoid a busy loop when no data is available.
                // The control handler is called before the sleep so
                // pending control connections are processed promptly.
                struct timespec ts;
                ts.tv_sec = 0;
                ts.tv_nsec = 10000000;  // 10ms
                nanosleep(&ts, nullptr);
                continue;
            }
            if (n <= 0) {
                connected = false;
                break;
            }
            out << "TCP recv " << n << " bytes\n";
            buffer.append(buf.data(), std::size_t(n));
            Bytes rawFrame;
            while (takeOneFrame(&buffer, &rawFrame)) {
                sessionControl.process();
                Frame frame;
                if (!parseMarconiFrame(rawFrame, &frame, &error)) {
                    err << "failed to parse frame: " << error << "\n";
                    continue;
                }
                if (frame.keyId == bootstrapKeyId) {
                    Bytes plaintext;
                    if (!decryptAesGcm(frame, bootstrapKey, &plaintext, &error)) {
                        err << "failed to decrypt bootstrap frame: " << error << "\n";
                        continue;
                    }
                    auto plainPacket = parsePlaintextFarsPacket(plaintext);
                    const Bytes& body = plainPacket.body;
                    const auto& klass = plainPacket.klass();
                    out << "boot " << klass << " bytes=" << plaintext.size() << "\n";
                    if (klass == "ClientHelloPacket") {
                        if (serverHelloBody.empty()) {
                            auto material = makePeerServerHelloMaterial(body, localHostName, &error);
                            if (material.serverHelloBody.empty()) {
                                err << "failed to build ServerHello: " << error << "\n";
                                return 1;
                            }
                            sessionKeyId = material.sessionKeyId;
                            sessionKey = material.sessionKey;
                            serverPublicKey = material.publicKey;
                            serverHelloBody = material.serverHelloBody;
                        }
                        Bytes response = makeServerHelloFrame(serverHelloBody, bootstrapKeyId, bootstrapKey, &error);
                        if (response.empty() || !writeAll(sock, response)) {
                            err << "failed to send ServerHello: " << error << "\n";
                            connected = false;
                            break;
                        }
                        out << "sent ServerHello\n";
                    } else if (klass == "PromoteConnectionPacket") {
                        out << "got PromoteConnection\n";
                    }
                    continue;
                }
                if (!sessionKeyId.empty() && frame.keyId == sessionKeyId) {
                    Bytes plaintext;
                    if (!decryptAesGcm(frame, sessionKey, &plaintext, &error)) {
                        err << "failed to decrypt session frame: " << error << "\n";
                        continue;
                    }
                    ++sessionFrames;
                    auto plainPacket = parsePlaintextFarsPacket(plaintext);
                    const Bytes& body = plainPacket.body;
                    const auto& klass = plainPacket.klass();
                    const auto& payload = plainPacket.payload();
                    if (klass == "DeviceDataPacket") {
                        std::string innerClass;
                        Bytes innerPayload;
                        if (decryptInnerDeviceData(payload, bootstrapKeyId, bootstrapKey, &innerClass, &innerPayload,
                                                   &error)) {
                            out << "session DeviceData inner=" << innerClass << "\n";
                            if (innerClass == "ClientDeviceConnectPacket") {
                                if (auto info = parseDeviceConnectPayload(innerPayload)) {
                                    peerHostName = info->hostName;
                                    peerChannel = info->channel;
                                    peerChannelKnown = true;
                                    out << "peer DeviceConnect host=" << peerHostName << " channel=" << peerChannel
                                        << "\n";
                                    PersistedPeerState updated;
                                    updated.valid = !peerIp.empty();
                                    updated.peerAddress = peerIp;
                                    updated.peerHostName = peerHostName;
                                    updated.localHostName = localHostName;
                                    updated.localChannel = std::uint32_t(localChannel);
                                    updated.peerChannel = peerChannel;
                                    updated.settingsCounter = peerState.settingsCounter;
                                    updated.enabled = peerState.enabled;
                                    if (saveKnownPeerState(updated)) {
                                        peerState = updated;
                                        reconnectEnabled = !noReconnect;
                                        savedPeerPresenceEnabled = true;
                                        savedPeerReconnectEnabled = !noReconnect;
                                        out << "saved paired peer " << peerHostName << "@" << peerIp
                                            << " state=" << stateFile << "\n";
                                    }
                                }
                                if (!sentServerConnect) {
                                    const Bytes frame = makeServerConnectDeviceDataFrame(
                                        localHostName, localFlowSlot(), bootstrapKeyId, bootstrapKey, sessionKeyId,
                                        sessionKey, &error);
                                    if (frame.empty() || !writeAll(sock, frame)) {
                                        err << "failed to send DeviceData(ServerDeviceConnect): " << error << "\n";
                                        connected = false;
                                        break;
                                    }
                                    sentServerConnect = true;
                                    out << "sent DeviceData(ServerDeviceConnect) x1 channel=" << localFlowSlot()
                                        << "\n";
                                }
                                // Do not start a second outbound connection while handling an inbound session.
                                // This double-handshake is crash-prone on Windows Logi Options+.
                            } else if (innerClass == "SettingsPacket") {
                                lastSettingsCounter = settingsCounterFromPayload(innerPayload, lastSettingsCounter);
                                const auto settingsRows = parseSettingsRows(innerPayload);
                                if (const auto settingsPlan = analyzeSettingsReplyPlan(settingsRows, localHostName,
                                                                                       std::uint32_t(localChannel),
                                                                                       peerHostName, peerChannel);
                                    settingsPlan.action == lib::SettingsReplyPlan::Action::RemoveFromFlow) {
                                    PersistedPeerState resetState;
                                    resetState.enabled = true;
                                    resetState.localHostName = localHostName;
                                    resetState.localChannel = std::uint32_t(localChannel);
                                    const PersistedPeerState removedPeerState = peerState;
                                    peerState = resetState;
                                    reconnectEnabled = false;
                                    savedPeerPresenceEnabled = false;
                                    savedPeerReconnectEnabled = false;
                                    adState.pairAdvertise = false;
                                    adState.untilMs = 0;
                                    advertisePeerAddress.clear();
                                    pendingOutboundPeer.clear();
                                    queuedSavedPeerOutbound = false;
                                    adState.startRemovePendingGuard(elapsedMs(daemonStart) + kPairAfterRemoveTimeoutMs,
                                                                    removeGuardFile, err);
                                    if (removedPeerState.valid && !removePeerState(stateFile, removedPeerState))
                                        err << "failed to remove peer state " << stateFile << "\n";
                                    if (removedPeerState.valid && !removePeerState(lastPeerFile, removedPeerState))
                                        err << "failed to remove last-peer state " << lastPeerFile << "\n";
                                    out << "peer requested remove-from-flow over active session; cleared persisted "
                                           "reconnect state\n";
                                    continue;
                                }
                                peerState.settingsCounter = lastSettingsCounter;
                                if (peerState.valid)
                                    saveKnownPeerState(peerState);
                                out << "peer Settings counter=" << lastSettingsCounter << "\n";
                                const Bytes inKbdLinkTail = extractDeviceDataSettingsTail(payload, bootstrapKeyId);
                                std::uint32_t peerChannelForSettings = peerChannel;
                                std::uint32_t peerKbdChannelForSettings = peerChannel;
                                std::uint32_t localKbdChannelForSettings = configuredLocalKeyboardChannel;
                                for (const auto& row : settingsRows) {
                                    out << "peer Settings row host=" << row.hostName
                                        << (row.isCompact ? "(compact) " : "") << " channel=" << row.channel
                                        << " keyboardChannel=" << row.keyboardChannel << " enabled=" << int(row.enabled)
                                        << "\n";
                                    if (!row.isCompact && row.hostName == peerHostName && row.channel == peerChannel) {
                                        peerChannelForSettings = row.channel;
                                        peerKbdChannelForSettings =
                                            row.keyboardChannel == lib::unsetSettingsKeyboardChannel()
                                                ? row.channel
                                                : row.keyboardChannel;
                                    } else if (!configuredKeyboardLinkTail.empty() && !row.isCompact &&
                                               row.hostName == localHostName) {
                                        localKbdChannelForSettings = row.keyboardChannel;
                                    }
                                }
                                if (!inKbdLinkTail.empty())
                                    out << "captured peer SettingsPacket keyboard-link tail bytes="
                                        << inKbdLinkTail.size() << "\n";
                                if (!sentSettings) {
                                    std::uint32_t responseCounter = lastSettingsCounter + 1;
                                    const Bytes& keyboardLinkTail = !configuredKeyboardLinkTail.empty()
                                                                        ? configuredKeyboardLinkTail
                                                                        : inKbdLinkTail;
                                    Bytes frame = makeSettingsDeviceDataFrameFromTemplateRows(
                                        settingsRows, localHostName, std::uint32_t(localChannel),
                                        localKbdChannelForSettings, peerHostName, peerChannelForSettings,
                                        peerKbdChannelForSettings, responseCounter, peerState.enabled, true,
                                        bootstrapKeyId, bootstrapKey, keyboardLinkTail, sessionKeyId, sessionKey,
                                        &error);
                                    if (frame.empty() || !writeAll(sock, frame)) {
                                        err << "failed to send DeviceData(SettingsPacket): " << error << "\n";
                                        connected = false;
                                        break;
                                    }
                                    sentSettings = true;
                                    out << "building peer Settings row host=" << localHostName
                                        << " channel=" << std::uint32_t(localChannel)
                                        << " keyboardChannel=" << localKbdChannelForSettings
                                        << " peerHost=" << peerHostName << " peerChannel=" << peerChannelForSettings
                                        << " peerKeyboardChannel=" << peerKbdChannelForSettings << "\n";
                                    out << "sent DeviceData(SettingsPacket) x1 counter=" << responseCounter << "\n";
                                }
                            } else if (innerClass == "InitiateFlowPacket" && !sentSetCurrent) {
                                notePeerInitiateFlow(innerPayload, "peer", &peerFlow, out);
                                for (int i = 0; i < 1; ++i) {
                                    const Bytes frame =
                                        makeSetCurrentHostDeviceDataFrame(localFlowSlot(), bootstrapKeyId, bootstrapKey,
                                                                          sessionKeyId, sessionKey, &error);
                                    if (frame.empty() || !writeAll(sock, frame)) {
                                        err << "failed to send DeviceData(SetCurrentHost): " << error << "\n";
                                        connected = false;
                                        break;
                                    }
                                }
                                if (!connected)
                                    break;
                                sentSetCurrent = true;
                                out << "sent DeviceData(SetCurrentHost) x1 channel=" << localFlowSlot() << "\n";
                            } else if (innerClass == "SetCurrentHostPacket") {
                                out << "peer SetCurrentHost acknowledged\n";
                                const bool switchToPeerSlot = pendingLocalInitiateFlow;
                                pendingLocalInitiateFlow = false;
                                pendingLocalSwitchRetry.reset();
                                if (switchToPeerSlot && innerPayload.size() >= 4) {
                                    peerFlow.ackTarget = readU32BeAt(innerPayload, 0);
                                    peerFlow.ackSeen = true;
                                    ++peerFlow.ackSeq;
                                    out << "local InitiateFlow acknowledged targetFlowChannel=" << peerFlow.ackTarget
                                        << " seq=" << peerFlow.ackSeq << "\n";
                                }
                                hidSwitcher.switchLocalHidFromSetCurrentHost(innerPayload, "peer", switchToPeerSlot);
                                if (switchToPeerSlot)
                                    hidSwitcher.resetDedupState();
                                if (!sentGlobalOwner) {
                                    for (int i = 0; i < 1; ++i) {
                                        const Bytes frame =
                                            makeGlobalSetOwnerFrame(localHostName, sessionKeyId, sessionKey, &error);
                                        if (frame.empty() || !writeAll(sock, frame)) {
                                            err << "failed to send GlobalData(SetOwnerPacket self): " << error << "\n";
                                            connected = false;
                                            break;
                                        }
                                    }
                                    if (!connected)
                                        break;
                                    sentGlobalOwner = true;
                                    out << "sent GlobalData(SetOwnerPacket self) x1\n";
                                }
                            } else if (classifyClipboardPacket(innerClass) != lib::ClipboardPacketKind::Unknown) {
                                // handleClipboardPacket dropped localChannel /
                                // bootstrapKeyId / bootstrapKey after the protocol
                                // rewrite — the wire format doesn't need them.
                                (void)handleClipboardPacket(sock, sessionKeyId, sessionKey, localHostName,
                                                            clipboardState, innerClass, innerPayload, out, err, "peer");
                            }
                        } else
                            err << "failed to decrypt DeviceData inner: " << error << "\n";
                    } else if (klass == "HeartbeatPacket") {
                        const Bytes frame = makeHeartbeatEchoFrame(body, sessionKeyId, sessionKey, &error);
                        if (frame.empty() || !writeAll(sock, frame)) {
                            err << "failed to echo HeartbeatPacket: " << error << "\n";
                            connected = false;
                            break;
                        }
                        out << "echoed HeartbeatPacket\n";
                    } else if (klass == "GlobalDataPacket") {
                        std::string globalInnerClass;
                        Bytes globalInnerPayload;
                        std::string globalOwnerHost;
                        if (!parseGlobalDataPayload(payload, &globalInnerClass, &globalInnerPayload,
                                                    &globalOwnerHost)) {
                            err << "failed to parse GlobalDataPacket\n";
                            continue;
                        }
                        out << "peer GlobalData owner=" << globalOwnerHost << " inner=" << globalInnerClass << "\n";
                        (void)handleClipboardPacket(sock, sessionKeyId, sessionKey, localHostName, clipboardState,
                                                    globalInnerClass, globalInnerPayload, out, err, "peer");
                    } else
                        out << "session " << klass << " bytes=" << payload.size() << "\n";
                    continue;
                }
                err << "unknown keyId\n";
            }
        }
        out << "serve-peer finished sessionFrames=" << sessionFrames << " socketState=" << (connected ? 1 : 0)
            << " error=" << strerror(errno) << "\n";
        int result = sessionFrames > 0 ? 0 : 3;
        adState.pingedBeaconSources.clear();
        out << "cleared adState.pingedBeaconSources for reconnect\n";
        if (!runForever) {
            return result;
        }
        outboundHandshake.run(peerIp);
        // Reset advertising to forever after a session ends, so we keep answering
        // discovery requests while idle waiting for the next session.
        if (runForever && !manualAdvertise && !adState.advertisingActive(daemonStart)) {
            adState.untilMs = advertiseForever;
            adState.pairAdvertise = false;
        }
        out << "waiting for reconnect\n";
        sleepMs(int(kMainLoopIdleSleepMs));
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
