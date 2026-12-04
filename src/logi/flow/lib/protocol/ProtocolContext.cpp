#include "logi/flow/lib/protocol/ProtocolContext.hpp"

#include "logi/flow/lib/protocol/FlowProtocolInternal.hpp"
#include "logi/flow/lib/protocol/PlaintextPacket.hpp"

namespace logi::flow::lib {
namespace {
core::Error invalid(std::string message) {
    return {core::ErrorCode::InvalidArgument, std::move(message)};
}
bool validKeyboard(const Bytes& bytes) {
    return bytes.empty() ||
           (bytes.size() == 8 && readU32BeAt(bytes, 0) != 0xffffffffU && readU32BeAt(bytes, 4) != 0xffffffffU);
}
}

core::Result<ProtocolContext> ProtocolContext::create(ProtocolIdentity identity) {
    if (identity.device.size() != 8 || !validKeyboard(identity.keyboard))
        return invalid("Flow identities must contain eight bytes; unknown keyboard identity must be empty");
    return ProtocolContext(std::move(identity));
}

core::Result<bool> ProtocolContext::setKeyboardIdentity(Bytes identity) {
    if (!validKeyboard(identity))
        return invalid("invalid keyboard protocol identity");
    _identity.keyboard = std::move(identity);
    return true;
}

core::Result<Bytes> ProtocolContext::deviceConnectBody(bool server, const std::string& host,
                                                       std::uint32_t channel) const {
    if (host.empty() || host.size() > 64 || host.find_first_of("\r\n\0", 0, 3) != std::string::npos)
        return invalid("invalid Flow hostname");
    return deviceConnectBodyWithIdentity(_identity, server ? "ServerDeviceConnectPacket" : "ClientDeviceConnectPacket",
                                         host, channel);
}

core::Result<DeviceConnectInfo> ProtocolContext::deviceConnect(ByteView payload) const {
    const auto parsed = deviceConnectWithIdentity(_identity, Bytes(payload));
    if (!parsed)
        return core::Error(core::ErrorCode::Protocol, "invalid DeviceConnect payload");
    return *parsed;
}

core::Result<Bytes> ProtocolContext::settingsBody(const SettingsPacket& settings) const {
    auto body = settingsBodyWithIdentity(_identity, settings);
    if (body.empty())
        return invalid("invalid Settings topology or hostname");
    return body;
}

core::Result<Bytes> ProtocolContext::settingsTableBody(const DecodedSettings& settings) const {
    auto body = settingsTableBodyWithIdentity(_identity, settings);
    if (body.empty())
        return invalid("invalid exact Settings table");
    return body;
}

core::Result<HostRemovalSettings> ProtocolContext::hostRemovalBodies(const DecodedSettings& current,
                                                                     const std::string& localHost,
                                                                     std::uint32_t localChannel,
                                                                     const std::string& targetHost,
                                                                     std::uint32_t targetChannel) const {
    return hostRemovalBodiesWithIdentity(_identity, current, localHost, localChannel, targetHost, targetChannel);
}

core::Result<Bytes> ProtocolContext::removalBody(std::uint32_t local, std::uint32_t peer, std::uint32_t counter) const {
    auto body = removalBodyWithIdentity(_identity, local, peer, counter);
    if (body.empty())
        return invalid("invalid removal channels");
    return body;
}

core::Result<DecodedSettings> ProtocolContext::settings(ByteView payload) const {
    return settingsWithIdentity(_identity, Bytes(payload));
}

core::Result<std::uint32_t> ProtocolContext::settingsCounter(ByteView payload) const {
    return settingsCounterWithIdentity(_identity, Bytes(payload));
}

core::Result<Bytes> ProtocolContext::deviceDataBody(const Bytes& innerFrame, std::uint32_t channel,
                                                    const Bytes& keyboardTail) const {
    return deviceDataBodyWithIdentity(_identity, innerFrame, channel, keyboardTail);
}

core::Result<Bytes> ProtocolContext::deviceInnerFrame(const Bytes& devicePayload) const {
    return deviceInnerFrameWithIdentity(_identity, devicePayload);
}

core::Result<Bytes> ProtocolContext::deviceFrame(const Bytes& body, std::uint32_t channel, DevicePacketProfile profile,
                                                 const Bytes& bootstrapId, const Bytes& bootstrapKey,
                                                 const Bytes& sessionId, const Bytes& sessionKey,
                                                 const Bytes& keyboardTail) const {
    if (body.empty())
        return invalid("cannot wrap an empty inner packet");
    int innerPad = 0;
    int outerPad = 0;
    switch (profile) {
        case DevicePacketProfile::Connect:
            innerPad = kServerConnectInnerPad;
            outerPad = kServerConnectOuterPad;
            break;
        case DevicePacketProfile::Settings:
            innerPad = kSettingsInnerPad;
            outerPad = kSettingsOuterPad;
            break;
        case DevicePacketProfile::InitiateForward:
            innerPad = kInitiateFlowForwardInnerPad;
            outerPad = kInitiateFlowForwardOuterPad;
            break;
        case DevicePacketProfile::InitiateReverse:
            innerPad = kInitiateFlowReverseInnerPad;
            outerPad = kInitiateFlowReverseOuterPad;
            break;
        case DevicePacketProfile::SetCurrentHost:
            innerPad = kSetCurrentHostInnerPad;
            outerPad = kSetCurrentHostOuterPad;
            break;
    }
    std::string error;
    const auto plaintext = wrapPacketBody(body, innerPad, &error);
    if (plaintext.empty())
        return core::Error(core::ErrorCode::Protocol, error);
    const auto inner = buildMarconiFrame(bootstrapId, bootstrapKey, plaintext, &error);
    if (inner.empty())
        return core::Error(core::ErrorCode::Crypto, error);
    auto frame = makeWrappedMarconiFrame(deviceDataBodyWithIdentity(_identity, inner, channel, keyboardTail), outerPad,
                                         sessionId, sessionKey, &error);
    if (frame.empty())
        return core::Error(core::ErrorCode::Crypto, error);
    return frame;
}

core::Result<FarsPacket> ProtocolContext::devicePacket(const Bytes& payload, const Bytes& bootstrapId,
                                                       const Bytes& bootstrapKey) const {
    auto inner = deviceInnerFrameWithIdentity(_identity, payload);
    if (!inner)
        return inner.error();
    Frame frame;
    Bytes plaintext;
    std::string error;
    if (!parseMarconiFrame(inner.value(), &frame, &error) || frame.keyId != bootstrapId)
        return core::Error(core::ErrorCode::Protocol, "invalid bootstrap DeviceData frame");
    if (!decryptAesGcm(frame, bootstrapKey, &plaintext, &error))
        return core::Error(core::ErrorCode::Crypto, error);
    auto packet = parsePlaintextFarsPacket(plaintext);
    if (!packet.parsed())
        return core::Error(core::ErrorCode::Protocol, "invalid inner FARS packet");
    return FarsPacket{packet.klass(), packet.payload()};
}

core::Result<Bytes> ProtocolContext::discoveryBody(DiscoveryKind kind, const std::string& host, std::uint32_t channel,
                                                   std::uint8_t presence, std::optional<Bytes> beaconTail) const {
    const Bytes tail = beaconTail.has_value() ? *beaconTail : hexToBytes(std::string(kBeaconTailBroadcast));
    return discoveryBodyWithIdentity(_identity, kind, host, channel, presence, tail);
}

core::Result<Bytes> ProtocolContext::discoveryFrame(DiscoveryKind kind, const std::string& host, std::uint32_t channel,
                                                    const Bytes& bootstrapId, const Bytes& bootstrapKey,
                                                    std::uint8_t presence, std::optional<int> randomLength,
                                                    std::optional<Bytes> beaconTail) const {
    const int padding = randomLength.value_or(kind == DiscoveryKind::Initiate ? kDiscoveryPad
                                              : kind == DiscoveryKind::Beacon ? kBeaconPad
                                                                              : kPingPad);
    auto body = discoveryBody(kind, host, channel, presence, std::move(beaconTail));
    if (!body)
        return body.error();
    std::string error;
    auto frame = makeWrappedMarconiFrame(body.value(), padding, bootstrapId, bootstrapKey, &error);
    if (frame.empty())
        return core::Error(core::ErrorCode::Crypto, error);
    return frame;
}

}
