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
#include "logi/flow/cli/DeviceSettingsState.hpp"
#include "logi/flow/cli/DiscoveryPolicy.hpp"
#include "logi/flow/cli/DiscoveryProcessor.hpp"
#include "logi/flow/cli/HIDHostSwitcher.hpp"
#include "logi/flow/cli/HidSwitch.hpp"
#include "logi/flow/cli/InboundPeerPolicy.hpp"
#include "logi/flow/cli/InboundSessionRunner.hpp"
#include "logi/flow/cli/OutboundHandshakeRunner.hpp"
#include "logi/flow/cli/OutboundQueue.hpp"
#include "logi/flow/cli/OutboundSessionState.hpp"
#include "logi/flow/cli/PairingCompletionPolicy.hpp"
#include "logi/flow/cli/PeerDaemon.hpp"
#include "logi/flow/cli/PeerFlowState.hpp"
#include "logi/flow/cli/PeerMatcher.hpp"
#include "logi/flow/cli/PeerState.hpp"
#include "logi/flow/cli/PreSessionControlHandler.hpp"
#include "logi/flow/cli/PresenceBroadcaster.hpp"
#include "logi/flow/cli/RuntimeDeviceSettings.hpp"
#include "logi/flow/cli/ScanRunner.hpp"
#include "logi/flow/cli/SessionRuntimeConfig.hpp"
#include "logi/flow/cli/SocketUtil.hpp"
#include "logi/flow/cli/UdpSender.hpp"
#include "logi/flow/lib/FlowProtocol.hpp"

#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <netinet/in.h>
#include <optional>
#include <set>
#include <string>
#include <system_error>

namespace logi::flow::cli {

using logi::flow::lib::clearConfiguredDeviceIdentity;
using logi::flow::lib::makeDeviceIdentityFromUniq;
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
    ssize_t n = 0;
    do {
        n = recv(fd.get(), buf.data(), buf.size(), 0);
    } while (n < 0 && errno == EINTR);
    return n > 0;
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

    // Long-lived daemon sessions share one fair scheduler. Keep the bounded
    // serve-peer command's single-connection characterization path unchanged.
    if (cfg.runForever) {
        if (cfg.controlPort > 0 && daemonAlreadyRunning(cfg.controlBindAddress, cfg.controlPort)) {
            out << "daemon already running\n";
            return 0;
        }
        return runPeerDaemon(std::move(cfg), out, err);
    }

    const SessionRuntimeConfig sessionConfig = makeSessionRuntimeConfig(cfg);
    PersistedPeerState& peerState = cfg.peerState;
    PeerConnectionState connection{
        .reconnectEnabled = cfg.reconnectEnabled,
        .savedPeerPresenceEnabled = cfg.savedPeerPresenceEnabled,
        .savedPeerReconnectEnabled = cfg.savedPeerReconnectEnabled,
    };
    bool flowServiceEnabled = true;

    constexpr std::int64_t kHidSwitchDedupeMs = 10000;
    constexpr std::int64_t kUdpDrainPollMs = 50;
    constexpr std::int64_t kHidAsyncChangeHostTimeoutMs = 150;

    auto saveKnownPeerState = [&](const PersistedPeerState& state) {
        if (!savePeerState(sessionConfig.stateFile, state)) {
            err << "failed to save peer state " << sessionConfig.stateFile << "\n";
            return false;
        }
        // The primary snapshot is authoritative. A diagnostic mirror failure
        // cannot undo that commit, but must not be silently ignored.
        if (!savePeerState(sessionConfig.lastPeerFile, state))
            err << "warning: primary peer state saved but diagnostic peer snapshot failed "
                << sessionConfig.lastPeerFile << "\n";
        return true;
    };
    // Only the selected configured physical mouse may supply durable history.
    // An explicit different --flow-device, absent uniq, or fallback wire identity
    // must not accidentally borrow the configured mouse's cache namespace.
    std::optional<ConfiguredFlowDevice> settingsDevice;
    if (cfg.daemonSettings.flowDevice && !cfg.flowDeviceUniq.empty()) {
        auto selected = *cfg.daemonSettings.flowDevice;
        selected.uniq = cfg.flowDeviceUniq;
        const auto selectedKey = DeviceSettingsState::physicalKey(selected);
        if (selectedKey && selectedKey == DeviceSettingsState::physicalKey(*cfg.daemonSettings.flowDevice))
            settingsDevice = std::move(selected);
    }
    DeviceSettingsState deviceSettings(sessionConfig.stateFile, settingsDevice, lib::legacyIdentitySnapshot(), err);
    deviceSettings.load();
    RuntimeDeviceSettings devices(std::move(cfg.daemonSettings),
                                  {
                                      .load = [] { return loadDaemonSettings(defaultDaemonSettingsFilePath()); },
                                      .save =
                                          [](const DaemonSettings& settings) {
                                              return saveDaemonSettings(defaultDaemonSettingsFilePath(), settings);
                                          },
                                      .probeKeyboardChannel = [](const DaemonSettings& settings) -> std::optional<int> {
                                          const auto keyboard = resolveConfiguredKeyboardDevice(settings);
                                          return keyboard ? inferFlowChannelFromHidDevice(keyboard->path, 250, nullptr)
                                                          : std::nullopt;
                                      },
                                  },
                                  out, err);
    devices.initialize();

    PeerFlowState peerFlow;
    ClipboardSyncState clipboardState;
    std::string error;
    UniqueFd serverFd(createTcpServer(cfg.bindAddress, kFlowTunnelPort, err, "Flow TCP"));
    if (!serverFd)
        return 1;
    bool controlEnabled = cfg.controlPort > 0;
    UniqueFd controlFd;
    if (controlEnabled) {
        if (daemonAlreadyRunning(cfg.controlBindAddress, cfg.controlPort)) {
            out << "daemon already running on "
                << ((cfg.controlBindAddress.empty() || isAnyAddress(cfg.controlBindAddress)) ? "127.0.0.1"
                                                                                             : cfg.controlBindAddress)
                << ":" << cfg.controlPort << "\n";
            return 0;
        }
        controlFd.reset(createTcpServer(cfg.controlBindAddress, cfg.controlPort, err, "control"));
        if (!controlFd)
            return 1;
    }
    UniqueFd udpFd(createUdpBind(cfg.bindAddress, kDiscoveryPort, err, "discovery", true));
    UniqueFd udpPeerFd(createUdpBind(cfg.bindAddress, kPeerDiscoveryPort, err, "peer discovery", true));
    const auto localIps = localIpv4Addresses(false);
    out << formatServeConfigBanner(cfg);
    out.flush();
    const auto daemonStart = Clock::now();
    AdvertisingState adState =
        AdvertisingState::makeInitial(sessionConfig.manualAdvertise, sessionConfig.removeGuardFile);
    UdpSender udp{.localChannel = sessionConfig.localChannel,
                  .bootstrapKeyId = sessionConfig.bootstrapKeyId,
                  .bootstrapKey = sessionConfig.bootstrapKey,
                  .error = error,
                  .localHostName = sessionConfig.localHostName,
                  .broadcastAddress = cfg.broadcastAddress};
    PeerMatcher matcher{.peerState = peerState, .connection = connection};
    DiscoveryPolicy discoveryPolicy{
        .matcher = matcher,
        .adState = adState,
        .peerState = peerState,
        .peerAddress = cfg.peerAddress,
        .connection = connection,
        .daemonStart = daemonStart,
        .out = out,
        .saveKnownPeerState = [&](const logi::flow::cli::PersistedPeerState& s) { return saveKnownPeerState(s); }};
    OutboundSessionState outboundSession;
    PairingCompletionPolicy pairingCompletion{
        .config = sessionConfig,
        .advertising = adState,
        .connection = connection,
        .peer = peerState,
        .out = out,
        .err = err,
        .removeState = [](const std::string& path, const PersistedPeerState& peer) {
            return removePeerState(path, peer);
        }};
    InboundPeerPolicy inboundPeers{.config = sessionConfig,
                                   .peerAddress = cfg.peerAddress,
                                   .connection = connection,
                                   .peer = peerState,
                                   .advertising = adState,
                                   .daemonStart = daemonStart,
                                   .out = out,
                                   .loadSavedPeers = loadPeerStates};
    OutboundQueue outQueue{.adState = adState,
                           .matcher = matcher,
                           .peerState = peerState,
                           .outboundSessionActive = outboundSession.active,
                           .peerAddress = cfg.peerAddress,
                           .removeGuardFile = sessionConfig.removeGuardFile,
                           .connection = connection,
                           .out = out,
                           .daemonStart = daemonStart};
    PresenceBroadcaster presence{adState, daemonStart, udp, cfg.peerAddress, connection, cfg.broadcastAddress};

    HIDHostSwitcher hidSwitcher{peerState, devices.settings(), out, static_cast<int>(kHidAsyncChangeHostTimeoutMs),
                                static_cast<int>(kHidSwitchDedupeMs)};
    auto reloadRuntimeDeviceSettings = [&] {
        auto result = devices.reload();
        hidSwitcher.refreshDeviceSettings();
        return result;
    };
    ScanRunner scanRunner{.bootstrapKeyId = sessionConfig.bootstrapKeyId,
                          .bootstrapKey = sessionConfig.bootstrapKey,
                          .error = error,
                          .localIps = localIps,
                          .adState = adState,
                          .daemonStart = daemonStart,
                          .localChannel = sessionConfig.localChannel,
                          .broadcastAddress = cfg.broadcastAddress,
                          .peerAddress = cfg.peerAddress};
    DiscoveryProcessor discovery{
        .udpFd = udpFd.get(),
        .udpPeerFd = udpPeerFd.get(),
        .bootstrapKeyId = sessionConfig.bootstrapKeyId,
        .bootstrapKey = sessionConfig.bootstrapKey,
        .localIps = localIps,
        .adState = adState,
        .matcher = matcher,
        .peerState = peerState,
        .udp = udp,
        .outQueue = outQueue,
        .daemonStart = daemonStart,
        .connection = connection,
        .peerAddress = cfg.peerAddress,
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
                                  const std::string& h) { return discoveryPolicy.shouldAnswerBeacon(a, c, h); },
        .observed =
            [&](const UdpDatagram& datagram, std::uint16_t port, const lib::DiscoveryObservation& observation) {
                scanRunner.observe(datagram, port, observation);
            }};

    ControlDispatcher dispatcher{
        .peerState = peerState,
        .adState = adState,
        .peerFlow = peerFlow,
        .clipboardState = clipboardState,
        .udp = udp,
        .daemonStart = daemonStart,
        .localChannel = sessionConfig.localChannel,
        .removeGuardFile = sessionConfig.removeGuardFile,
        .stateFile = sessionConfig.stateFile,
        .lastPeerFile = sessionConfig.lastPeerFile,
        .peerAddress = cfg.peerAddress,
        .broadcastAddress = cfg.broadcastAddress,
        .flowServiceEnabled = flowServiceEnabled,
        .connection = connection,
        .manualAdvertise = sessionConfig.manualAdvertise,
        .noReconnect = sessionConfig.noReconnect,
        .out = out,
        .scanFromDaemon = [&](int scanMs, bool active, bool debug) { return scanRunner.begin(scanMs, active, debug); },
        .reloadDeviceSettings = reloadRuntimeDeviceSettings,
        .handleDeviceSettings =
            [&](const Args& tokens) {
                return handleDeviceSettingsCommand(tokens, reloadRuntimeDeviceSettings, out, err);
            },
        .setFlowServiceEnabled = [&](bool enabled) { hidSwitcher.setEnabled(enabled && peerState.enabled); },
        .unpairCleanup =
            [&] {
                static_cast<void>(deviceSettings.clearPeerTopology(
                    sessionConfig.localHostName, static_cast<std::uint32_t>(sessionConfig.localChannel)));
            }};

    // Local clients belong to the daemon, not an individual Flow connection.
    // Partial commands and deferred scans survive inbound/outbound transitions.
    ControlInput controlInput;
    PreSessionControlHandler preSessionControl{.controlFd = controlFd.get(),
                                               .controlEnabled = controlEnabled,
                                               .dispatcher = dispatcher,
                                               .controlInput = controlInput};

    SessionRuntimeContext sessionRuntime{
        .config = sessionConfig,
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
        .localKeyboardChannel = devices.keyboardChannel(),
        .keyboardLinkTail = devices.keyboardLinkTail(),
        .connection = connection,
        .error = error,
        .daemonStart = daemonStart,
        .out = out,
        .err = err,
        .saveKnownPeerState = [&](const logi::flow::cli::PersistedPeerState& s) { return saveKnownPeerState(s); },
        .observeKeyboardIdentity = [&](const Bytes& payload) { devices.observeKeyboardIdentity(payload); },
        .keyboardSerialIdentity = [&] { return devices.keyboardSerialIdentity(); },
        .deviceSettings = &deviceSettings};
    OutboundHandshakeRunner outboundHandshake{sessionRuntime};

    // Manual advertising gates fresh pairing, not reconnecting a saved peer.
    // Do not depend on Windows initiating TCP in response to passive beacons.
    // Use the existing saved-peer handshake and keep removal/no-reconnect policy.
    if (connection.reconnectEnabled && !peerState.peerAddress.empty() &&
        !adState.removePendingGuardActive(daemonStart, sessionConfig.removeGuardFile)) {
        udp.sendBroadcastPresenceTo(peerState.peerAddress);
        outQueue.queueSavedPeerOutbound(peerState.peerAddress, peerState.peerChannel, peerState.peerHostName,
                                        "startup");
    }

    auto loopStart = Clock::now();
    int acceptedSock = -1;
    std::string peerIp;
    std::uint16_t peerPort = 0;
    while (elapsedMs(loopStart) < cfg.timeoutMs && acceptedSock < 0) {
        if (!connection.pendingOutboundPeer.empty()) {
            std::string target = std::exchange(connection.pendingOutboundPeer, {});
            bool wasPairingAttempt = adState.pairingAdvertiseActive(daemonStart);
            if (wasPairingAttempt)
                adState.pairOutboundAttempted = true;
            connection.lastSavedPeerOutboundMs = elapsedMs(daemonStart);
            outboundHandshake.run(target);
            connection.queuedSavedPeerOutbound = false;
            if (wasPairingAttempt)
                pairingCompletion.finishOutboundAttempt(outboundSession);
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
        if (acceptedSock >= 0 && inboundPeers.evaluate(peerIp) != InboundAdmission::Accepted) {
            UniqueFd rejectedSock(acceptedSock);
            acceptedSock = -1;
        }
    }
    if (acceptedSock < 0) {
        err << "no TCP peer connected\n";
        return 1;
    }
    UniqueFd sessionSock(acceptedSock);
    int sock = sessionSock.get();
    // recv must not block control-port servicing.
    setNonblock(sock);
    out << "accepted " << peerIp << ":" << peerPort << "\n";
    const auto session = runInboundSession(sessionRuntime, sock, peerIp, loopStart, cfg.timeoutMs);
    const int sessionFrames = session.frames;
    out << "serve-peer finished sessionFrames=" << sessionFrames << " socketState=" << (session.connected ? 1 : 0)
        << "\n";
    adState.pingedBeaconSources.clear();
    out << "cleared adState.pingedBeaconSources for reconnect\n";
    return sessionFrames > 0 ? 0 : 3;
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
            std::cout
                << "A daemon is already reachable on 127.0.0.1:59900. Restart it to apply any changed settings.\n";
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
