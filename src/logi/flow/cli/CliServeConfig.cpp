#include "logi/flow/cli/CliServeConfig.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/CliOptionParser.hpp"
#include "logi/flow/cli/CliUsage.hpp"
#include "logi/flow/cli/HidSwitch.hpp"
#include "logi/flow/cli/SocketUtil.hpp"

#include <filesystem>
#include <iostream>
#include <sstream>

namespace logi::flow::cli {

using logi::flow::lib::flowSlotFromLocalChannel;

namespace {

bool looksLikeHidrawPath(const std::string& path) {
    return path.starts_with("/dev/hidraw");
}

std::string hidrawUniqForPath(const std::string& path) {
    for (const auto& device : enumerateHidrawDevices()) {
        if (device.path == path)
            return device.uniq;
    }
    return {};
}

std::optional<std::uint32_t> fallbackFlowChannel(const ServeConfig& cfg) {
    if (cfg.daemonSettings.flowDevice.has_value() &&
        cfg.daemonSettings.flowDevice.value().lastKnownFlowChannel.has_value()) {
        return cfg.daemonSettings.flowDevice.value().lastKnownFlowChannel;
    }
    if (cfg.peerState.valid)
        return cfg.peerState.localChannel;
    return std::nullopt;
}

}

std::optional<ServeConfig> parseServeConfig(const Args& args, std::ostream& out, std::ostream& err) {
    ServeConfig cfg;

    if (rejectRemovedLocalChannel(args, err))
        return std::nullopt;

    if (hasArg(args, "--auto-flow-channel")) {
        err << "--auto-flow-channel was removed; omit --flow-channel and pass --flow-device to read Easy-Switch\n";
        return std::nullopt;
    }

    Args optionArgs = args;
    if (!optionArgs.empty() && optionArgs.front() == "serve-peer")
        optionArgs.erase(optionArgs.begin());
    std::string optionError;
    if (!parseCliOptions(optionArgs,
                         {{"--bind", true},
                          {"--peer", true},
                          {"--broadcast", true},
                          {"--timeout-ms", true},
                          {"--forever", false},
                          {"--state-file", true},
                          {"--flow-device", true},
                          {"--manual-advertise", false},
                          {"--no-reconnect", false},
                          {"--local-hostname", true},
                          {"--flow-channel", true},
                          {"--control-port", true},
                          {"--control-bind", true}},
                         false, "serve-peer", &optionError)) {
        err << optionError << "\n";
        return std::nullopt;
    }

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
    cfg.daemonSettings = loadDaemonSettings(defaultDaemonSettingsFilePath());
    cfg.peerState = loadPeerState(cfg.stateFile);

    bool settingsDirty = false;
    if (const auto resolved = resolveConfiguredFlowDevice(cfg.daemonSettings); resolved.has_value()) {
        if (cfg.daemonSettings.flowDevice.has_value() && cfg.daemonSettings.flowDevice->path != resolved->path) {
            cfg.daemonSettings.flowDevice->path = resolved->path;
            settingsDirty = true;
        }
    }
    if (const auto resolved = resolveConfiguredKeyboardDevice(cfg.daemonSettings); resolved.has_value()) {
        if (cfg.daemonSettings.keyboardDevice.has_value() &&
            cfg.daemonSettings.keyboardDevice->path != resolved->path) {
            cfg.daemonSettings.keyboardDevice->path = resolved->path;
            settingsDirty = true;
        }
    }
    if (settingsDirty) {
        if (!saveDaemonSettings(defaultDaemonSettingsFilePath(), cfg.daemonSettings))
            err << "warning: failed to save daemon settings\n";
    }

    cfg.flowDevicePath = argValue(args, "--flow-device");
    if (cfg.flowDevicePath.empty()) {
        if (const auto savedDevice = resolveConfiguredFlowDevice(cfg.daemonSettings); savedDevice.has_value()) {
            cfg.flowDevicePath = savedDevice->path;
            cfg.flowDeviceUniq = savedDevice->uniq;
        } else if (cfg.daemonSettings.flowDevice.has_value()) {
            cfg.flowDevicePath = cfg.daemonSettings.flowDevice.value().path;
            cfg.flowDeviceUniq = cfg.daemonSettings.flowDevice.value().uniq;
        }
    }
    if (!cfg.flowDevicePath.empty()) {
        if (!looksLikeHidrawPath(cfg.flowDevicePath)) {
            err << "invalid --flow-device; use /dev/hidrawN\n";
            return std::nullopt;
        }
        if (cfg.flowDeviceUniq.empty())
            cfg.flowDeviceUniq = hidrawUniqForPath(cfg.flowDevicePath);
        setenv("LOGI_FLOW_DEVICE", cfg.flowDevicePath.c_str(), 1);
    }
    if (const auto savedKeyboard = resolveConfiguredKeyboardDevice(cfg.daemonSettings))
        cfg.keyboardDevicePath = savedKeyboard->path;

    cfg.manualAdvertise = hasArg(args, "--manual-advertise");
    cfg.noReconnect = hasArg(args, "--no-reconnect");
    cfg.reconnectEnabled = !cfg.noReconnect && cfg.peerState.valid;
    cfg.savedPeerPresenceEnabled = cfg.reconnectEnabled;
    cfg.savedPeerReconnectEnabled = cfg.reconnectEnabled;

    cfg.localHostName = argValue(args, "--local-hostname");
    if (cfg.localHostName.empty() && cfg.peerState.valid && !cfg.peerState.localHostName.empty())
        cfg.localHostName = cfg.peerState.localHostName;
    if (cfg.localHostName.empty())
        cfg.localHostName = systemHostName();

    const std::string flowChannelArg = flowChannelValue(args);
    if (!flowChannelArg.empty()) {
        if (flowChannelArg == "auto") {
            err << "--flow-channel=auto was removed; omit --flow-channel and pass --flow-device\n";
            return std::nullopt;
        }
        auto v = parseInt(flowChannelArg);
        if (!v || *v < 0 || *v > 255) {
            err << "invalid --flow-channel; use 0..255 (0-based protocol slot, e.g. 0 = Easy-Switch 1)\n";
            return std::nullopt;
        }
        cfg.localChannel = static_cast<std::uint32_t>(*v);
    } else {
        if (cfg.flowDevicePath.empty()) {
            err << "missing Flow channel; pass --flow-channel N, --flow-device /dev/hidrawN, or configure one with "
                   "`logi-flow-cli setup` (or `device add --kind mouse ...`)\n";
            return std::nullopt;
        }
        std::string hidMessage;
        if (auto inferred = inferFlowChannelFromHidDevice(cfg.flowDevicePath, 1000, &err, &hidMessage)) {
            cfg.localChannel = *inferred;
            out << "selected " << hidMessage << "\n";
        } else {
            if (const auto fallback = fallbackFlowChannel(cfg); fallback.has_value()) {
                cfg.localChannel = fallback.value();
                out << "selected fallback flowChannel=" << cfg.localChannel
                    << " because Easy-Switch inference failed: " << hidMessage << "\n";
            } else {
                err << "failed to infer Flow channel from Easy-Switch: " << hidMessage << "\n";
                return std::nullopt;
            }
        }
    }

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

    cfg.bootstrapKeyHex = kBootstrapKeyHex;
    cfg.bootstrapKeyIdHex = kBootstrapKeyIdHex;

    return cfg;
}

std::string formatServeConfigBanner(const ServeConfig& cfg) {
    std::ostringstream out;
    out << (cfg.manualAdvertise ? "listening as " : "advertising/listening as ") << cfg.localHostName
        << " flowChannel=" << cfg.localChannel << " flowSlot=" << flowSlotFromLocalChannel(cfg.localChannel);
    std::error_code removeGuardEc;
    const bool removePending =
        !cfg.removeGuardFile.empty() && std::filesystem::exists(cfg.removeGuardFile, removeGuardEc) && !removeGuardEc;
    out << " tcp=" << cfg.bindAddress << ":" << kFlowTunnelPort << " broadcast=" << cfg.broadcastAddress
        << (cfg.runForever ? " forever" : "")
        << (cfg.controlPort > 0 ? " control=" + cfg.controlBindAddress + ":" + std::to_string(cfg.controlPort) : "")
        << (cfg.flowDevicePath.empty() ? "" : " flowDevice=" + cfg.flowDevicePath)
        << (cfg.keyboardDevicePath.empty() ? "" : " keyboardDevice=" + cfg.keyboardDevicePath)
        << (cfg.manualAdvertise ? " manual-advertise" : "")
        << (cfg.reconnectEnabled ? " reconnect=" + cfg.peerState.peerHostName + "@" + cfg.peerState.peerAddress : "")
        << (removePending ? " remove-pending" : "") << "\n";
    return out.str();
}

}
