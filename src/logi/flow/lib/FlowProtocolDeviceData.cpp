#include "logi/flow/lib/FlowProtocolInternal.hpp"

#include "logi/flow/lib/PacketReader.hpp"

namespace logi::flow::lib {

Bytes makeDeviceDataBody(const Bytes& innerFrame, std::uint32_t channel) {
    Bytes payload;
    payload.append(deviceIdentity());
    appendU32Be(&payload, channel);
    payload.append(hexToBytes("030302"));
    appendSizeT(&payload, innerFrame.size() + kDeviceDataTailLength);
    payload.push_back(1);
    appendSizeT(&payload, innerFrame.size());
    appendSizeT(&payload, kDefaultAllocator.size());
    append(&payload, kDefaultAllocator);
    payload.append(innerFrame);
    payload.append(kDeviceDataTailLength, '\0');
    return makeFarsPacket("DeviceDataPacket", 1, payload);
}

Bytes makeDeviceDataBody(const Bytes& innerFrame, std::uint32_t channel, const Bytes& kbdLinkTail) {
    Bytes payload;
    payload.append(deviceIdentity());
    appendU32Be(&payload, channel);
    payload.append(hexToBytes("030302"));
    appendSizeT(&payload, innerFrame.size() + kDeviceDataTailLength);
    payload.push_back(1);
    appendSizeT(&payload, innerFrame.size());
    appendSizeT(&payload, kDefaultAllocator.size());
    append(&payload, kDefaultAllocator);
    payload.append(innerFrame);
    if (kbdLinkTail.size() == static_cast<std::size_t>(kDeviceDataTailLength))
        payload.append(kbdLinkTail);
    else
        payload.append(kDeviceDataTailLength, '\0');
    return makeFarsPacket("DeviceDataPacket", 1, payload);
}

Bytes makeKeyboardLinkTail(const std::string& deviceUuid, const std::string& deviceType, int tailLength) {
    Bytes tail;
    tail.push_back('{');
    for (char c : deviceUuid) {
        tail.push_back(c);
        tail.push_back(0);
    }
    tail.push_back('}');
    tail.push_back(0);
    for (char c : deviceType) {
        tail.push_back(c);
        tail.push_back(0);
    }
    while (static_cast<int>(tail.size()) < tailLength)
        tail.push_back(0);
    if (static_cast<int>(tail.size()) > tailLength)
        tail.resize(tailLength);
    return tail;
}

Bytes makeDeviceDataPlaintextForInnerBody(const Bytes& innerBody, std::uint32_t outerChannel, int innerRandomLength,
                                          int outerRandomLength, const Bytes& bootstrapKeyId, const Bytes& bootstrapKey,
                                          std::string* error) {
    const Bytes innerPlaintext = wrapPacketBody(innerBody, innerRandomLength, error);
    if (innerPlaintext.empty())
        return {};

    const Bytes innerFrame =
        buildMarconiFrame(bootstrapKeyId, bootstrapKey, innerPlaintext, randomBytes(kAesGcmNonceBytes, error), error);
    if (innerFrame.empty())
        return {};

    return wrapPacketBody(makeDeviceDataBody(innerFrame, outerChannel), outerRandomLength, error);
}

Bytes makeDeviceDataPlaintextForInnerBody(const Bytes& innerBody, std::uint32_t outerChannel, int innerRandomLength,
                                          int outerRandomLength, const Bytes& bootstrapKeyId, const Bytes& bootstrapKey,
                                          const Bytes& kbdLinkTail, std::string* error) {
    const Bytes innerPlaintext = wrapPacketBody(innerBody, innerRandomLength, error);
    if (innerPlaintext.empty())
        return {};

    const Bytes innerFrame =
        buildMarconiFrame(bootstrapKeyId, bootstrapKey, innerPlaintext, randomBytes(kAesGcmNonceBytes, error), error);
    if (innerFrame.empty())
        return {};

    return wrapPacketBody(makeDeviceDataBody(innerFrame, outerChannel, kbdLinkTail), outerRandomLength, error);
}

Bytes makeServerConnectDeviceDataPlaintext(const std::string& hostName, std::uint32_t channel,
                                           const Bytes& bootstrapKeyId, const Bytes& bootstrapKey, std::string* error) {
    return makeDeviceDataPlaintextForInnerBody(makeServerDeviceConnectBody(hostName, channel), channel,
                                               kServerConnectInnerPad, kServerConnectOuterPad, bootstrapKeyId,
                                               bootstrapKey, error);
}

Bytes makeServerConnectDeviceDataFrame(const std::string& hostName, std::uint32_t channel, const Bytes& bootstrapKeyId,
                                       const Bytes& bootstrapKey, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                       std::string* error) {
    const Bytes plaintext =
        makeServerConnectDeviceDataPlaintext(hostName, channel, bootstrapKeyId, bootstrapKey, error);
    if (plaintext.empty())
        return {};
    return buildMarconiFrame(sessionKeyId, sessionKey, plaintext, randomBytes(kAesGcmNonceBytes, error), error);
}

Bytes makeClientConnectDeviceDataFrame(const std::string& hostName, std::uint32_t channel, const Bytes& bootstrapKeyId,
                                       const Bytes& bootstrapKey, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                       std::string* error) {
    const Bytes plaintext = makeDeviceDataPlaintextForInnerBody(makeClientDeviceConnectBody(hostName, channel), channel,
                                                                kServerConnectInnerPad, kServerConnectOuterPad,
                                                                bootstrapKeyId, bootstrapKey, error);
    if (plaintext.empty())
        return {};
    return buildMarconiFrame(sessionKeyId, sessionKey, plaintext, randomBytes(kAesGcmNonceBytes, error), error);
}

Bytes makeSettingsDeviceDataPlaintext(const std::string& localHostName, std::uint32_t localChannel,
                                      const std::string& peerHostName, std::uint32_t peerChannel,
                                      std::uint32_t settingsCounter, bool peerEnabled, bool localEnabled,
                                      const Bytes& bootstrapKeyId, const Bytes& bootstrapKey, std::string* error) {
    return makeDeviceDataPlaintextForInnerBody(makeSettingsBody(localHostName, localChannel, peerHostName, peerChannel,
                                                                settingsCounter, peerEnabled, localEnabled),
                                               flowSlotFromLocalChannel(localChannel), kSettingsInnerPad,
                                               kSettingsOuterPad, bootstrapKeyId, bootstrapKey, error);
}

Bytes makeSettingsDeviceDataFrame(const std::string& localHostName, std::uint32_t localChannel,
                                  const std::string& peerHostName, std::uint32_t peerChannel,
                                  std::uint32_t settingsCounter, bool peerEnabled, bool localEnabled,
                                  const Bytes& bootstrapKeyId, const Bytes& bootstrapKey, const Bytes& sessionKeyId,
                                  const Bytes& sessionKey, std::string* error) {
    const Bytes plaintext =
        makeSettingsDeviceDataPlaintext(localHostName, localChannel, peerHostName, peerChannel, settingsCounter,
                                        peerEnabled, localEnabled, bootstrapKeyId, bootstrapKey, error);
    if (plaintext.empty())
        return {};
    return buildMarconiFrame(sessionKeyId, sessionKey, plaintext, randomBytes(kAesGcmNonceBytes, error), error);
}

Bytes makeSettingsDeviceDataPlaintext(const std::string& localHostName, std::uint32_t localChannel,
                                      const std::string& peerHostName, std::uint32_t peerChannel,
                                      std::uint32_t settingsCounter, bool peerEnabled, bool localEnabled,
                                      const Bytes& bootstrapKeyId, const Bytes& bootstrapKey, const Bytes& kbdLinkTail,
                                      std::string* error) {
    return makeDeviceDataPlaintextForInnerBody(makeSettingsBody(localHostName, localChannel, peerHostName, peerChannel,
                                                                settingsCounter, peerEnabled, localEnabled),
                                               flowSlotFromLocalChannel(localChannel), kSettingsInnerPad,
                                               kSettingsOuterPad, bootstrapKeyId, bootstrapKey, kbdLinkTail, error);
}

Bytes makeSettingsDeviceDataPlaintext(const std::string& localHostName, std::uint32_t localChannel,
                                      std::uint32_t localKeyboardChannel, const std::string& peerHostName,
                                      std::uint32_t peerChannel, std::uint32_t peerKeyboardChannel,
                                      std::uint32_t settingsCounter, bool peerEnabled, bool localEnabled,
                                      const Bytes& bootstrapKeyId, const Bytes& bootstrapKey, const Bytes& kbdLinkTail,
                                      std::string* error) {
    return makeDeviceDataPlaintextForInnerBody(
        makeSettingsBody(localHostName, localChannel, peerHostName, peerChannel, settingsCounter, peerEnabled,
                         localEnabled, localKeyboardChannel, peerKeyboardChannel),
        flowSlotFromLocalChannel(localChannel), kSettingsInnerPad, kSettingsOuterPad, bootstrapKeyId, bootstrapKey,
        kbdLinkTail, error);
}

Bytes makeSettingsDeviceDataPlaintext(const std::string& localHostName, std::uint32_t localChannel,
                                      const std::string& peerHostName, std::uint32_t peerChannel,
                                      std::uint32_t peerKeyboardChannel, std::uint32_t settingsCounter,
                                      bool peerEnabled, bool localEnabled, const Bytes& bootstrapKeyId,
                                      const Bytes& bootstrapKey, const Bytes& kbdLinkTail, std::string* error) {
    return makeDeviceDataPlaintextForInnerBody(
        makeSettingsBody(localHostName, localChannel, peerHostName, peerChannel, settingsCounter, peerEnabled,
                         localEnabled, defaultSettingsKeyboardChannel(localChannel), peerKeyboardChannel),
        flowSlotFromLocalChannel(localChannel), kSettingsInnerPad, kSettingsOuterPad, bootstrapKeyId, bootstrapKey,
        kbdLinkTail, error);
}

Bytes makeSettingsDeviceDataFrame(const std::string& localHostName, std::uint32_t localChannel,
                                  std::uint32_t localKeyboardChannel, const std::string& peerHostName,
                                  std::uint32_t peerChannel, std::uint32_t peerKeyboardChannel,
                                  std::uint32_t settingsCounter, bool peerEnabled, bool localEnabled,
                                  const Bytes& bootstrapKeyId, const Bytes& bootstrapKey, const Bytes& kbdLinkTail,
                                  const Bytes& sessionKeyId, const Bytes& sessionKey, std::string* error) {
    const Bytes plaintext = makeSettingsDeviceDataPlaintext(
        localHostName, localChannel, localKeyboardChannel, peerHostName, peerChannel, peerKeyboardChannel,
        settingsCounter, peerEnabled, localEnabled, bootstrapKeyId, bootstrapKey, kbdLinkTail, error);
    if (plaintext.empty())
        return {};
    return buildMarconiFrame(sessionKeyId, sessionKey, plaintext, randomBytes(kAesGcmNonceBytes, error), error);
}

Bytes makeSettingsDeviceDataFrameFromTemplateRows(
    const std::vector<SettingsRow>& templateRows, const std::string& localHostName, std::uint32_t localChannel,
    std::uint32_t localKeyboardChannel, const std::string& peerHostName, std::uint32_t peerChannel,
    std::uint32_t peerKeyboardChannel, std::uint32_t settingsCounter, bool peerEnabled, bool localEnabled,
    const Bytes& bootstrapKeyId, const Bytes& bootstrapKey, const Bytes& kbdLinkTail, const Bytes& sessionKeyId,
    const Bytes& sessionKey, std::string* error) {
    const Bytes plaintext = makeDeviceDataPlaintextForInnerBody(
        makeSettingsBodyFromTemplateRows(templateRows, localHostName, localChannel, localKeyboardChannel,
                                         peerHostName, peerChannel, peerKeyboardChannel, settingsCounter, peerEnabled,
                                         localEnabled),
        flowSlotFromLocalChannel(localChannel), kSettingsInnerPad, kSettingsOuterPad, bootstrapKeyId, bootstrapKey,
        kbdLinkTail, error);
    if (plaintext.empty())
        return {};
    return buildMarconiFrame(sessionKeyId, sessionKey, plaintext, randomBytes(kAesGcmNonceBytes, error), error);
}

Bytes makeInitiateFlowDeviceDataPlaintext(std::uint32_t channel, std::uint32_t direction, float normalizedPosition,
                                          int innerRandomLength, int outerRandomLength, const Bytes& bootstrapKeyId,
                                          const Bytes& bootstrapKey, std::string* error) {
    return makeDeviceDataPlaintextForInnerBody(makeInitiateFlowBody(direction, normalizedPosition), channel,
                                               innerRandomLength, outerRandomLength, bootstrapKeyId, bootstrapKey,
                                               error);
}

Bytes makeInitiateFlowDeviceDataFrame(std::uint32_t channel, std::uint32_t direction, float normalizedPosition,
                                      int innerRandomLength, int outerRandomLength, const Bytes& bootstrapKeyId,
                                      const Bytes& bootstrapKey, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                      std::string* error) {
    const Bytes plaintext =
        makeInitiateFlowDeviceDataPlaintext(channel, direction, normalizedPosition, innerRandomLength,
                                            outerRandomLength, bootstrapKeyId, bootstrapKey, error);
    if (plaintext.empty())
        return {};
    return buildMarconiFrame(sessionKeyId, sessionKey, plaintext, randomBytes(kAesGcmNonceBytes, error), error);
}

Bytes makeInitiateFlowDeviceDataPlaintext(std::uint32_t channel, std::uint32_t direction, float normalizedPosition,
                                          const Bytes& bootstrapKeyId, const Bytes& bootstrapKey, std::string* error) {
    const bool reverseDirection = direction == 0;
    return makeInitiateFlowDeviceDataPlaintext(
        channel, direction, normalizedPosition,
        reverseDirection ? kInitiateFlowReverseInnerPad : kInitiateFlowForwardInnerPad,
        reverseDirection ? kInitiateFlowReverseOuterPad : kInitiateFlowForwardOuterPad, bootstrapKeyId, bootstrapKey,
        error);
}

Bytes makeInitiateFlowDeviceDataFrame(std::uint32_t channel, std::uint32_t direction, float normalizedPosition,
                                      const Bytes& bootstrapKeyId, const Bytes& bootstrapKey, const Bytes& sessionKeyId,
                                      const Bytes& sessionKey, std::string* error) {
    const Bytes plaintext = makeInitiateFlowDeviceDataPlaintext(channel, direction, normalizedPosition, bootstrapKeyId,
                                                                bootstrapKey, error);
    if (plaintext.empty())
        return {};
    return buildMarconiFrame(sessionKeyId, sessionKey, plaintext, randomBytes(kAesGcmNonceBytes, error), error);
}

Bytes makeInitiateFlowDeviceDataPlaintext(std::uint32_t channel, bool reverseDirection, const Bytes& bootstrapKeyId,
                                          const Bytes& bootstrapKey, std::string* error) {
    return makeInitiateFlowDeviceDataPlaintext(
        channel, reverseDirection ? 0u : 1u, reverseDirection ? kFlowEdgePositionReverse : kFlowEdgePositionForward,
        reverseDirection ? kInitiateFlowReverseInnerPad : kInitiateFlowForwardInnerPad,
        reverseDirection ? kInitiateFlowReverseOuterPad : kInitiateFlowForwardOuterPad, bootstrapKeyId, bootstrapKey,
        error);
}

Bytes makeInitiateFlowDeviceDataFrame(std::uint32_t channel, bool reverseDirection, const Bytes& bootstrapKeyId,
                                      const Bytes& bootstrapKey, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                      std::string* error) {
    return makeInitiateFlowDeviceDataFrame(
        channel, reverseDirection ? 0u : 1u, reverseDirection ? kFlowEdgePositionReverse : kFlowEdgePositionForward,
        reverseDirection ? kInitiateFlowReverseInnerPad : kInitiateFlowForwardInnerPad,
        reverseDirection ? kInitiateFlowReverseOuterPad : kInitiateFlowForwardOuterPad, bootstrapKeyId, bootstrapKey,
        sessionKeyId, sessionKey, error);
}

Bytes makeSetCurrentHostDeviceDataPlaintext(std::uint32_t channel, const Bytes& bootstrapKeyId,
                                            const Bytes& bootstrapKey, std::string* error) {
    return makeDeviceDataPlaintextForInnerBody(makeSetCurrentHostBody(channel), channel, kSetCurrentHostInnerPad,
                                               kSetCurrentHostOuterPad, bootstrapKeyId, bootstrapKey, error);
}

Bytes makeSetCurrentHostDeviceDataFrame(std::uint32_t channel, const Bytes& bootstrapKeyId, const Bytes& bootstrapKey,
                                        const Bytes& sessionKeyId, const Bytes& sessionKey, std::string* error) {
    const Bytes plaintext = makeSetCurrentHostDeviceDataPlaintext(channel, bootstrapKeyId, bootstrapKey, error);
    if (plaintext.empty())
        return {};
    return buildMarconiFrame(sessionKeyId, sessionKey, plaintext, randomBytes(kAesGcmNonceBytes, error), error);
}

Bytes makeGlobalSetOwnerFrame(const std::string& localHostName, const Bytes& sessionKeyId, const Bytes& sessionKey,
                              std::string* error) {
    return makeWrappedMarconiFrame(makeGlobalDataBody(localHostName, makeSetOwnerBody(localHostName)),
                                   kGlobalSetOwnerPad, sessionKeyId, sessionKey, error);
}

Bytes makeHeartbeatFrame(std::uint8_t counter, const Bytes& sessionKeyId, const Bytes& sessionKey, std::string* error) {
    return makeWrappedMarconiFrame(buildHeartbeatBody(counter), kHeartbeatPad, sessionKeyId, sessionKey, error);
}

Bytes makeHeartbeatEchoFrame(const Bytes& heartbeatBody, const Bytes& sessionKeyId, const Bytes& sessionKey,
                             std::string* error) {
    return makeWrappedMarconiFrame(heartbeatBody, kHeartbeatPad, sessionKeyId, sessionKey, error);
}

bool extractDeviceDataInnerFrame(const Bytes& devicePayload, Bytes* innerFrame, std::string* error) {
    auto result = extractDeviceDataInnerFrameResult(devicePayload);
    if (!result) {
        setFlowProtocolError(error, result.error().message());
        return false;
    }
    if (innerFrame)
        *innerFrame = std::move(result.value());
    return true;
}

core::Result<Bytes> extractDeviceDataInnerFrameResult(const Bytes& devicePayload) {
    PacketReader reader(devicePayload);

    if (!reader.skip(deviceIdentity().size() + 4))
        return core::Error(core::ErrorCode::Protocol, "DeviceData payload too short");

    auto marker = reader.readBytes(3);
    if (!marker || marker.value() != std::string_view("\x03\x03\x02", 3))
        return core::Error(core::ErrorCode::Protocol, "DeviceData object marker invalid");

    auto totalLength = reader.readEncodedSize();
    if (!totalLength)
        return core::Error(core::ErrorCode::Protocol, "DeviceData total length invalid");

    auto innerMarker = reader.readU8();
    if (!innerMarker || innerMarker.value() != 0x01)
        return core::Error(core::ErrorCode::Protocol, "DeviceData inner marker invalid");

    auto innerLength = reader.readEncodedSize();
    if (!innerLength)
        return core::Error(core::ErrorCode::Protocol, "DeviceData inner length invalid");

    auto allocatorLength = reader.readEncodedSize();
    if (!allocatorLength)
        return core::Error(core::ErrorCode::Protocol, "DeviceData allocator length invalid");
    if (!reader.skip(static_cast<std::size_t>(allocatorLength.value().value)))
        return core::Error(core::ErrorCode::Protocol, "DeviceData allocator truncated");

    auto innerFrame = reader.readBytes(static_cast<std::size_t>(innerLength.value().value));
    if (!innerFrame)
        return core::Error(core::ErrorCode::Protocol, "DeviceData inner frame truncated");

    return Bytes(innerFrame.value());
}

bool decryptInnerDeviceData(const Bytes& devicePayload, const Bytes& bootstrapKeyId, const Bytes& bootstrapKey,
                            std::string* innerClass, Bytes* innerPayload, std::string* error) {
    Bytes innerFrameBytes;
    if (!extractDeviceDataInnerFrame(devicePayload, &innerFrameBytes, error))
        return false;

    Frame innerFrame;
    if (!parseMarconiFrame(innerFrameBytes, &innerFrame, error))
        return false;

    if (innerFrame.keyId != bootstrapKeyId) {
        setFlowProtocolError(error, "DeviceData inner keyId is not bootstrap");
        return false;
    }

    Bytes innerPlaintext;
    if (!decryptAesGcm(innerFrame, bootstrapKey, &innerPlaintext, error))
        return false;

    const auto offset = plaintextPacketOffset(innerPlaintext);
    const Bytes innerBody =
        offset.has_value() ? innerPlaintext.substr(static_cast<std::size_t>(offset.value())) : innerPlaintext;
    return parseFarsPacket(innerBody, innerClass, innerPayload);
}

Bytes extractDeviceDataSettingsTail(const Bytes& devicePayload, const Bytes& bootstrapKeyId) {
    constexpr std::size_t kInnerFrameLenOffset = 32;
    constexpr std::size_t kInnerFrameLenSize = 4;
    constexpr std::size_t kSettingsTailBytes = 84;

    const std::size_t pos = devicePayload.find(bootstrapKeyId);
    if (pos == Bytes::npos)
        return {};
    if (pos + kInnerFrameLenOffset + kInnerFrameLenSize > devicePayload.size())
        return {};

    const std::uint32_t innerFrameLen =
        (static_cast<std::uint32_t>(static_cast<unsigned char>(devicePayload[pos + kInnerFrameLenOffset])) << 24) |
        (static_cast<std::uint32_t>(static_cast<unsigned char>(devicePayload[pos + kInnerFrameLenOffset + 1])) << 16) |
        (static_cast<std::uint32_t>(static_cast<unsigned char>(devicePayload[pos + kInnerFrameLenOffset + 2])) << 8) |
        static_cast<std::uint32_t>(static_cast<unsigned char>(devicePayload[pos + kInnerFrameLenOffset + 3]));

    const std::size_t innerFrameTotal = pos + kInnerFrameLenOffset + kInnerFrameLenSize + innerFrameLen;
    if (innerFrameTotal + kSettingsTailBytes > devicePayload.size())
        return {};

    return Bytes(devicePayload.begin() + innerFrameTotal, devicePayload.begin() + innerFrameTotal + kSettingsTailBytes);
}

}  // namespace logi::flow::lib
