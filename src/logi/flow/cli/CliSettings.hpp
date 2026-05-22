
#pragma once

#include "logi/flow/cli/CliTypes.hpp"

#include <cstdint>
#include <string>

namespace logi::flow::cli {

/// Build, encrypt, and write a DeviceData(SettingsPacket) control frame.
/// Returns a status line suitable for the control socket.
Bytes sendPeerSettingsControlFrame(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                   const std::string& localHostName, std::uint32_t localChannel,
                                   const std::string& peerHostName, std::uint32_t peerChannel,
                                   std::uint32_t settingsCounter, bool peerEnabled, bool localEnabled,
                                   const Bytes& bootstrapKeyId, const Bytes& bootstrapKey, std::string* message);

}  // namespace logi::flow::cli
