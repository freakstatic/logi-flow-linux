
#pragma once

#include "logi/flow/cli/CliTypes.hpp"

#include <cstdint>
#include <string>

namespace logi::flow::cli {

// Compatibility helpers. Active control handlers use FlowSession instead; do
// not introduce another native Settings/removal path through these fd APIs.

/// Build, encrypt, and write a DeviceData(SettingsPacket) control frame.
/// Returns a status line suitable for the control socket.
Bytes sendPeerSettingsControlFrame(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                   const std::string& localHostName, std::uint32_t localChannel,
                                   std::uint32_t localKeyboardChannel, const std::string& peerHostName,
                                   std::uint32_t peerChannel, std::uint32_t peerKeyboardChannel,
                                   std::uint32_t settingsCounter, bool peerEnabled, bool localEnabled,
                                   const Bytes& bootstrapKeyId, const Bytes& bootstrapKey, const Bytes& keyboardLinkTail,
                                   std::string* message);

/// Send the captured Flow peer-removal SettingsPacket over an active tunnel.
bool sendPeerRemoveFromFlowControlFrame(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                        std::uint32_t localChannel, std::uint32_t peerChannel,
                                        std::uint32_t settingsCounter, const Bytes& bootstrapKeyId,
                                        const Bytes& bootstrapKey, const Bytes& keyboardLinkTail,
                                        std::string* message);

}  // namespace logi::flow::cli
