#pragma once

#include "logi/flow/lib/protocol/DevicePackets.hpp"
#include "logi/flow/lib/protocol/Discovery.hpp"
#include "logi/flow/lib/protocol/ProtocolIdentity.hpp"
#include "logi/flow/lib/protocol/Settings.hpp"

#include <string_view>
#include <utility>

namespace logi::flow::lib {

using ByteView = std::string_view;

// Value-type codec configuration. Distinct instances may be used concurrently;
// mutating one instance still requires the application's normal serialization.
class ProtocolContext {
public:
    [[nodiscard]] static core::Result<ProtocolContext> create(ProtocolIdentity identity);
    [[nodiscard]] const ProtocolIdentity& identity() const noexcept { return _identity; }
    [[nodiscard]] core::Result<bool> setKeyboardIdentity(Bytes identity);

    [[nodiscard]] core::Result<Bytes> deviceConnectBody(bool server, const std::string& host,
                                                        std::uint32_t channel) const;
    [[nodiscard]] core::Result<DeviceConnectInfo> deviceConnect(ByteView payload) const;
    [[nodiscard]] core::Result<Bytes> settingsBody(const SettingsPacket& settings) const;
    // Exact full-table serialization, without builder defaults or row insertion.
    [[nodiscard]] core::Result<Bytes> settingsTableBody(const DecodedSettings& settings) const;
    [[nodiscard]] core::Result<HostRemovalSettings> hostRemovalBodies(const DecodedSettings& current,
                                                                      const std::string& localHost,
                                                                      std::uint32_t localChannel,
                                                                      const std::string& targetHost,
                                                                      std::uint32_t targetChannel) const;
    [[nodiscard]] core::Result<Bytes> removalBody(std::uint32_t localChannel, std::uint32_t peerChannel,
                                                  std::uint32_t counter) const;
    [[nodiscard]] core::Result<DecodedSettings> settings(ByteView payload) const;
    [[nodiscard]] core::Result<std::uint32_t> settingsCounter(ByteView payload) const;
    [[nodiscard]] core::Result<Bytes> deviceFrame(const Bytes& innerBody, std::uint32_t channel,
                                                  DevicePacketProfile profile, const Bytes& bootstrapId,
                                                  const Bytes& bootstrapKey, const Bytes& sessionId,
                                                  const Bytes& sessionKey, const Bytes& keyboardTail = {}) const;
    [[nodiscard]] core::Result<FarsPacket> devicePacket(const Bytes& payload, const Bytes& bootstrapId,
                                                        const Bytes& bootstrapKey) const;
    [[nodiscard]] core::Result<Bytes> discoveryFrame(DiscoveryKind kind, const std::string& host, std::uint32_t channel,
                                                     const Bytes& bootstrapId, const Bytes& bootstrapKey,
                                                     std::uint8_t presence = 0) const;

private:
    explicit ProtocolContext(ProtocolIdentity identity) : _identity(std::move(identity)) {}
    ProtocolIdentity _identity;
};

}  // namespace logi::flow::lib
