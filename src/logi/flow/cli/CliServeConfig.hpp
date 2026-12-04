#pragma once

#include "logi/flow/cli/CliTypes.hpp"
#include "logi/flow/cli/DaemonSettings.hpp"
#include "logi/flow/cli/PeerState.hpp"

#include <cstdint>
#include <iosfwd>
#include <string>

namespace logi::flow::cli {

inline constexpr std::uint16_t kFlowTunnelPort = 59869;

inline constexpr std::uint16_t kFlowDiscoveryPort = 59870;

inline constexpr std::uint16_t kFlowPeerDiscoveryPort = 59871;

struct ServeConfig {
    std::string bindAddress = "0.0.0.0";
    std::string peerAddress;
    std::string broadcastAddress;
    int timeoutMs = 120000;
    bool runForever = false;

    std::string stateFile;
    std::string removeGuardFile;
    std::string lastPeerFile;

    DaemonSettings daemonSettings;

    std::string flowDevicePath;
    std::string flowDeviceUniq;

    std::string keyboardDevicePath;

    PersistedPeerState peerState;
    bool manualAdvertise = false;
    bool noReconnect = false;
    bool reconnectEnabled = false;
    bool savedPeerPresenceEnabled = false;
    bool savedPeerReconnectEnabled = false;

    std::string localHostName;
    int localChannel = 0;

    int controlPort = 0;
    std::string controlBindAddress = "127.0.0.1";

    std::string bootstrapKeyHex;
    std::string bootstrapKeyIdHex;
};

[[nodiscard]] std::optional<ServeConfig> parseServeConfig(const Args& args, std::ostream& out, std::ostream& err);

std::string formatServeConfigBanner(const ServeConfig& cfg);

}
