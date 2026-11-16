#include "logi/flow/cli/PeerDaemon.hpp"

#include "logi/flow/cli/CliDevice.hpp"
#include "logi/flow/cli/ControlInput.hpp"
#include "logi/flow/cli/DeviceSettingsState.hpp"
#include "logi/flow/cli/HIDHostSwitcher.hpp"
#include "logi/flow/cli/RuntimeDeviceSettings.hpp"
#include "logi/flow/cli/ScanRunner.hpp"
#include "logi/flow/cli/UdpSender.hpp"

#include <fcntl.h>
#include <future>
#include <poll.h>
#include <sstream>

namespace logi::flow::cli {
namespace {

PeerDaemon::Dial beginConnect(const std::string& address) {
    UniqueFd fd(socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
    if (!fd)
        return {};
    sockaddr_in endpoint{};
    endpoint.sin_family = AF_INET;
    endpoint.sin_port = htons(kFlowTunnelPort);
    if (!parseIp(address, &endpoint.sin_addr))
        return {};
    const auto result = connect(fd.get(), reinterpret_cast<const sockaddr*>(&endpoint), sizeof(endpoint));
    if (result != 0 && errno != EINPROGRESS)
        return {};
    return {std::move(fd), result != 0};
}

struct DeviceResult {
    DeviceCommandResult result;
    std::string output;
    std::string errors;
};

}  // namespace

int runPeerDaemon(ServeConfig cfg, std::ostream& out, std::ostream& err) {
    // Production owns endpoints/hardware; the coordinator owns scheduling. Tests
    // inject socketpairs and action sinks instead of binding these fixed ports.
    UniqueFd listener(createTcpServer(cfg.bindAddress, kFlowTunnelPort, err, "Flow TCP"));
    if (!listener)
        return 1;
    UniqueFd control;
    if (cfg.controlPort > 0) {
        control.reset(createTcpServer(cfg.controlBindAddress, cfg.controlPort, err, "control"));
        if (!control)
            return 1;
    }
    UniqueFd discovery(createUdpBind(cfg.bindAddress, kFlowDiscoveryPort, err, "discovery", true));
    UniqueFd directed(createUdpBind(cfg.bindAddress, kFlowPeerDiscoveryPort, err, "peer discovery", true));
    const auto localIps = localIpv4Addresses(false);
    const auto bootstrapId = lib::hexToBytes(cfg.bootstrapKeyIdHex);
    const auto bootstrapKey = lib::hexToBytes(cfg.bootstrapKeyHex);
    std::string udpError;
    UdpSender udp{cfg.localChannel, bootstrapId, bootstrapKey, udpError, cfg.localHostName, cfg.broadcastAddress};
    const auto started = Clock::now();
    AdvertisingState scanAdvertising;
    ScanRunner scans{bootstrapId, bootstrapKey, udpError, localIps, scanAdvertising, started,
                      cfg.localChannel, cfg.broadcastAddress, cfg.peerAddress};

    std::optional<ConfiguredFlowDevice> settingsDevice;
    if (cfg.daemonSettings.flowDevice && !cfg.flowDeviceUniq.empty()) {
        auto selected = *cfg.daemonSettings.flowDevice;
        selected.uniq = cfg.flowDeviceUniq;
        if (DeviceSettingsState::physicalKey(selected) ==
            DeviceSettingsState::physicalKey(*cfg.daemonSettings.flowDevice))
            settingsDevice = std::move(selected);
    }
    DeviceSettingsState settings(cfg.stateFile, settingsDevice, lib::legacyIdentitySnapshot(), err);
    settings.load();
    RuntimeDeviceSettings devices(cfg.daemonSettings, {
        .load = [] { return loadDaemonSettings(defaultDaemonSettingsFilePath()); },
        .save = [](const auto& value) { return saveDaemonSettings(defaultDaemonSettingsFilePath(), value); },
        .probeKeyboardChannel = [](const auto& value) -> std::optional<int> {
            const auto keyboard = resolveConfiguredKeyboardDevice(value);
            return keyboard ? inferFlowChannelFromHidDevice(keyboard->path, 250, nullptr) : std::nullopt;
        },
    }, out, err);
    devices.initialize();
    PersistedPeerState physicalPeer;
    physicalPeer.localChannel = static_cast<std::uint32_t>(cfg.localChannel);
    physicalPeer.localHostName = cfg.localHostName;
    HIDHostSwitcher hid(physicalPeer, devices.settings(), out, 150, 10000);
    session::FlowOwnership physicalOwnership;
    std::unique_ptr<PeerDaemon> daemon;
    auto deviceWork = std::make_shared<std::optional<std::future<DeviceResult>>>();
    PeerDaemon::Services services{
        .save = [&](const PersistedPeersState& value) {
            if (!savePeerStates(cfg.stateFile, value)) {
                err << "failed to save primary peer registry\n";
                return false;
            }
            if (!savePeerStates(cfg.lastPeerFile, value))
                err << "warning: peer registry committed but diagnostic mirror save failed\n";
            return true;
        },
        .connect = beginConnect,
        .presence = [&](const std::string& address) { udp.sendBroadcastPresenceTo(address); },
        .switchDevice = [&](const std::string& id, std::uint64_t generation, const auto& peer,
                            std::uint32_t keyboard, const auto& event, const auto& policy) {
            const HidPeerTarget target{id, generation, peer.localChannel, peer.peerChannel,
                                        devices.keyboardChannel(), keyboard};
            hid.switchForPeer(target, event.channel,
                event.toPeer ? "peer departure" : "peer return", event.toPeer, policy);
            if (event.toPeer && event.source == session::SwitchDevice::Source::Acknowledgement)
                hid.resetPeerDedupState(id, generation);
        },
        .cancelSwitches = [&](const auto& id, std::uint64_t generation) { hid.cancelPeerSwitches(id, generation); },
        .setEnabled = [&](bool enabled) { hid.setEnabled(enabled); },
        .ownerChanged = [&](const auto& owner) {
            if (owner.known() && (!physicalOwnership.known() || physicalOwnership.host() != owner.host() ||
                                  physicalOwnership.os() != owner.os()))
                physicalOwnership.observeRemote({{}, 0, owner.host(), static_cast<std::uint8_t>(owner.os())});
        },
        .learnKeyboard = [&](const Bytes& value) { devices.observeKeyboardIdentity(value); },
        .settings = [&] { return settings.body(); },
        .saveSettings = [&](const Bytes& body) { return settings.update(body); },
        .scan = [&](int ms, bool active, bool debug) { return scans.begin(ms, active, debug); },
        .deviceCommand = [&](const Args& tokens) -> ControlReply {
            if (*deviceWork)
                return Bytes("error another device operation is in progress\n");
            // HID classification and config probes do not run on either tunnel's
            // reader. The result is imported on this thread after completion.
            deviceWork->emplace(std::async(std::launch::async, [tokens] {
                std::ostringstream output, errors;
                auto result = handleDeviceSettingsCommand(tokens, [] { return Bytes("ok device saved\n"); },
                                                           output, errors);
                return DeviceResult{std::move(result), output.str(), errors.str()};
            }));
            return PendingControlReply{
                .expiresAt = Clock::now() + std::chrono::seconds(30),
                .poll = [&, deviceWork](Clock::time_point) -> std::optional<Bytes> {
                    if (!*deviceWork || (*deviceWork)->wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                        return {};
                    auto result = (*deviceWork)->get();
                    deviceWork->reset();
                    out << result.output;
                    err << result.errors;
                    if (result.result.refreshSessions && result.result.reply.starts_with("ok"))
                        return std::get<Bytes>(daemon->control({"reload-devices"}));
                    return result.result.reply;
                },
            };
        },
        .reloadDevices = [&] {
            static_cast<void>(devices.reload());
            hid.refreshDeviceSettings();
            if (daemon)
                daemon->updateKeyboard(devices.keyboardChannel(), lib::configuredKeyboardIdentity(),
                                       devices.keyboardSerialIdentity(), devices.keyboardLinkTail());
        },
    };
    try {
        daemon = std::make_unique<PeerDaemon>(cfg, loadPeerStates(cfg.stateFile), std::move(services), out, err);
    } catch (const std::exception& exception) {
        err << "daemon startup refused: " << exception.what() << '\n';
        return 1;
    }
    daemon->updateKeyboard(devices.keyboardChannel(), lib::configuredKeyboardIdentity(),
                           devices.keyboardSerialIdentity(), devices.keyboardLinkTail());
    ControlInput controls;
    out << formatServeConfigBanner(cfg) << " peerCapacity=2\n";
    out.flush();
    std::set<std::string> answeredBeacons;
    while (cfg.runForever || elapsedMs(started) < cfg.timeoutMs) {
        const auto now = session::SessionTime::now();
        for (unsigned budget = 0; budget < 4; ++budget) {
            std::string address;
            UniqueFd socket(acceptPending(listener.get(), &address, nullptr));
            if (!socket)
                break;
            fcntl(socket.get(), F_SETFL, fcntl(socket.get(), F_GETFL, 0) | O_NONBLOCK);
            static_cast<void>(daemon->accept(std::move(socket), address, now));
        }
        for (const auto [fd, port] : {std::pair{discovery.get(), kFlowDiscoveryPort},
                                     std::pair{directed.get(), kFlowPeerDiscoveryPort}}) {
            UdpDatagram datagram;
            for (unsigned budget = 0; fd >= 0 && budget < 64 && recvUdpDatagram(fd, &datagram); ++budget) {
                if (localIps.contains(datagram.senderAddress))
                    continue;
                const auto observation = lib::parseDiscoveryDatagram(datagram.data, bootstrapId, bootstrapKey);
                if (!observation)
                    continue;
                scans.observe(datagram, port, *observation);
                const bool initiate = observation->packetClass == "InitiateDiscoveryPacket";
                const bool beacon = observation->packetClass == "BeaconPacket";
                const bool ping = observation->packetClass == "PingPacket";
                if (daemon->discovered(datagram.senderAddress, observation->flowChannel, observation->hostName,
                                       initiate || beacon || ping)) {
                    if (initiate || (beacon && (port == kFlowPeerDiscoveryPort ||
                        answeredBeacons.insert(datagram.senderAddress).second)))
                        udp.sendDiscoveryReplyTo(datagram.senderAddress, port, initiate && port == kFlowDiscoveryPort);
                }
            }
        }
        hid.pollOwnership(physicalOwnership, static_cast<std::uint32_t>(cfg.localChannel), err);
        daemon->observeMouse(physicalOwnership.localMouse());
        daemon->updateKeyboard(devices.keyboardChannel(), lib::configuredKeyboardIdentity(),
                               devices.keyboardSerialIdentity(), devices.keyboardLinkTail());
        daemon->advance(now);
        controls.process(control.get(), [&](const std::string& command) {
            return daemon->control(splitWhitespace(command));
        });
        if (!cfg.runForever && !daemon->hasConnections() && daemon->totalFrames() > 0)
            return 0;
        std::vector<pollfd> events;
        for (const int fd : {listener.get(), control.get(), discovery.get(), directed.get()})
            if (fd >= 0)
                events.push_back({fd, POLLIN, 0});
        for (const auto fd : daemon->descriptors())
            events.push_back({fd, POLLIN, 0});
        static_cast<void>(poll(events.data(), events.size(), daemon->waitMs(session::SessionTime::now())));
    }
    return daemon->totalFrames() > 0 ? 0 : 1;
}

}  // namespace logi::flow::cli
