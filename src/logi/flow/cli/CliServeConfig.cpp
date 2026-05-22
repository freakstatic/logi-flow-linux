
#include "logi/flow/cli/CliServeConfig.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/CliUsage.hpp"    // rejectRemovedLocalChannel
#include "logi/flow/cli/HidSwitch.hpp"   // inferFlowChannelFromHidDevice
#include "logi/flow/cli/SocketUtil.hpp"  // defaultIpv4BroadcastAddress, validIpOrAny, systemHostName

#include <filesystem>
#include <sstream>

namespace logi::flow::cli {

using logi::flow::lib::flowSlotFromLocalChannel;

namespace {

bool looksLikeHidrawPath(const std::string& path) {
    return path.rfind("/dev/hidraw", 0) == 0;
}

}  // namespace

std::optional<ServeConfig> parseServeConfig(const Args& args, std::ostream& out, std::ostream& err) {
    ServeConfig cfg;

    if (rejectRemovedLocalChannel(args, err))
        return std::nullopt;

    cfg.bindAddress = argValue(args, "--bind");
    if (cfg.bindAddress.empty())
        cfg.bindAddress = "0.0.0.0";

    cfg.peerAddress = argValue(args, "--peer");

    cfg.broadcastAddress = argValue(args, "--broadcast");
    if (cfg.broadcastAddress.empty())
        cfg.broadcastAddress = defaultIpv4BroadcastAddress(cfg.bindAddress);

    if (!validIpOrAny(cfg.bindAddress) || (!cfg.peerAddress.empty() && !validIpOrAny(cfg.peerAddress)) ||
        !validIpOrAny(cfg.broadcastAddress)) {
        err << "invalid --bind, --peer, or --broadcast address\n";
        return std::nullopt;
    }

    const auto timeoutValue = argValue(args, "--timeout-ms");
    if (!timeoutValue.empty()) {
        auto v = parseInt(timeoutValue);
        if (!v || *v < 1000) {
            err << "invalid --timeout-ms\n";
            return std::nullopt;
        }
        cfg.timeoutMs = *v;
    }

    cfg.runForever = hasArg(args, "--forever");

    cfg.stateFile = argValue(args, "--state-file");
    if (cfg.stateFile.empty())
        cfg.stateFile = defaultPeerStateFilePath();
    cfg.removeGuardFile = cfg.stateFile + ".remove-pending";
    cfg.lastPeerFile = cfg.stateFile + ".last";

    // The daemon should start from a clean pairing state on every run.
    // Remove the persisted paired-peer file before any fallback logic can
    // load values from it.
    if (!removePeerStateFile(cfg.stateFile)) {
        err << "failed to remove persisted peer state " << cfg.stateFile << "\n";
        return std::nullopt;
    }

    cfg.flowDevicePath = argValue(args, "--flow-device");
    if (!cfg.flowDevicePath.empty()) {
        if (!looksLikeHidrawPath(cfg.flowDevicePath)) {
            err << "invalid --flow-device; use /dev/hidrawN\n";
            return std::nullopt;
        }
        setenv("LOGI_FLOW_DEVICE", cfg.flowDevicePath.c_str(), 1);
    }

    cfg.manualAdvertise = hasArg(args, "--manual-advertise");
    cfg.noReconnect = hasArg(args, "--no-reconnect");
    cfg.reconnectEnabled = !cfg.manualAdvertise && !cfg.noReconnect && cfg.peerState.valid;
    cfg.savedPeerPresenceEnabled = cfg.reconnectEnabled;
    cfg.savedPeerReconnectEnabled = cfg.reconnectEnabled;

    // Local identity: --local-hostname wins; otherwise prefer the
    // saved peer's local hostname; otherwise the system hostname.
    cfg.localHostName = argValue(args, "--local-hostname");
    if (cfg.localHostName.empty() && cfg.peerState.valid && !cfg.peerState.localHostName.empty())
        cfg.localHostName = cfg.peerState.localHostName;
    if (cfg.localHostName.empty())
        cfg.localHostName = systemHostName();

    // Flow channel: explicit N beats auto, auto-channel-from-HID beats saved state.
    const std::string flowChannelArg = flowChannelValue(args);
    cfg.autoFlowChannel = hasArg(args, "--auto-flow-channel") || flowChannelArg.empty() || flowChannelArg == "auto";
    if (!cfg.autoFlowChannel) {
        auto v = parseInt(flowChannelArg);
        if (!v || *v < 0 || *v > 255) {
            err << "invalid --flow-channel; use N or auto\n";
            return std::nullopt;
        }
        cfg.localChannel = *v;
    } else {
        if (!cfg.flowDevicePath.empty()) {
            std::string hidMessage;
            // inferFlowChannelFromHidDevice writes a one-line diagnostic
            // to err on failure; we just pass it through.
            if (auto inferred = inferFlowChannelFromHidDevice(cfg.flowDevicePath, 1000, &err, &hidMessage)) {
                cfg.localChannel = *inferred;
                cfg.flowChannelFromHid = true;
                out << "auto-flow: selected " << hidMessage << "\n";
            } else {
                err << "auto-flow: " << hidMessage << "; falling back to saved state/LAN scan\n";
            }
        }
        if (!cfg.localChannel.has_value() && cfg.peerState.valid)
            cfg.localChannel = int(cfg.peerState.localChannel);
    }

    // Control socket: 0 disables; --control-port is required to enable.
    const auto controlPortValue = argValue(args, "--control-port");
    if (!controlPortValue.empty()) {
        auto v = parseInt(controlPortValue);
        if (!v || *v <= 0 || *v > 65535) {
            err << "invalid --control-port\n";
            return std::nullopt;
        }
        cfg.controlPort = *v;
    }
    cfg.controlBindAddress = argValue(args, "--control-bind");
    if (cfg.controlBindAddress.empty())
        cfg.controlBindAddress = "127.0.0.1";
    if (cfg.controlPort > 0 && !validIpOrAny(cfg.controlBindAddress)) {
        err << "invalid --control-bind address\n";
        return std::nullopt;
    }

    // Carry the bootstrap key material so the runtime doesn't have to
    // know the kBootstrapKeyHex / kBootstrapKeyIdHex symbols.
    cfg.bootstrapKeyHex = kBootstrapKeyHex;
    cfg.bootstrapKeyIdHex = kBootstrapKeyIdHex;

    return cfg;
}

std::string formatServeConfigBanner(const ServeConfig& cfg) {
    std::ostringstream out;
    out << (cfg.manualAdvertise ? "listening as " : "advertising/listening as ") << cfg.localHostName << " flowChannel="
        << (cfg.autoFlowChannel ? (cfg.localChannel.has_value() ? std::to_string(cfg.localChannel.value()) : "auto")
                                : std::to_string(cfg.localChannel.value()));
    if (cfg.localChannel.has_value())
        out << " flowSlot=" << flowSlotFromLocalChannel(std::uint32_t(cfg.localChannel.value()));
    out << " tcp=" << cfg.bindAddress << ":" << kFlowTunnelPort << " broadcast=" << cfg.broadcastAddress
        << (cfg.runForever ? " forever" : "")
        << (cfg.controlPort > 0 ? " control=" + cfg.controlBindAddress + ":" + std::to_string(cfg.controlPort) : "")
        << (cfg.flowDevicePath.empty() ? "" : " flowDevice=" + cfg.flowDevicePath)
        << (cfg.manualAdvertise ? " manual-advertise" : "")
        << (cfg.reconnectEnabled ? " reconnect=" + cfg.peerState.peerHostName + "@" + cfg.peerState.peerAddress : "")
        << (std::filesystem::exists(cfg.removeGuardFile) ? " remove-pending" : "") << "\n";
    return out.str();
}

}  // namespace logi::flow::cli
