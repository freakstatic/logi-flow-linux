#include "logi/flow/lib/protocol/FlowProtocolInternal.hpp"

#include <limits>

namespace logi::flow::lib {

Bytes makeDeviceDataBody(const Bytes& innerFrame, std::uint32_t channel) {
    return deviceDataBodyWithIdentity(legacyProtocolIdentity(), innerFrame, channel, {});
}

Bytes makeDeviceDataBody(const Bytes& innerFrame, std::uint32_t channel, const Bytes& kbdLinkTail) {
    return deviceDataBodyWithIdentity(legacyProtocolIdentity(), innerFrame, channel, kbdLinkTail);
}

Bytes deviceDataBodyWithIdentity(const ProtocolIdentity& identity, const Bytes& innerFrame, std::uint32_t channel,
                                 const Bytes& kbdLinkTail) {
    const Bytes marker = hexToBytes("030302");
    WireWriter payload(identity.device.size() + sizeof(std::uint32_t) + marker.size() +
                       encodedSizeTWidth(innerFrame.size() + kDeviceDataTailLength) + 1 +
                       encodedSizeTWidth(innerFrame.size()) + encodedSizeTWidth(kDefaultAllocator.size()) +
                       kDefaultAllocator.size() + innerFrame.size() + kDeviceDataTailLength);
    payload.raw(identity.device);
    payload.be32(channel);
    payload.raw(marker);
    payload.sizeT(innerFrame.size() + kDeviceDataTailLength);
    payload.byte(1);
    payload.sizeT(innerFrame.size());
    payload.string(kDefaultAllocator);
    payload.raw(innerFrame);
    if (kbdLinkTail.size() == static_cast<std::size_t>(kDeviceDataTailLength))
        payload.raw(kbdLinkTail);
    else
        payload.zeros(kDeviceDataTailLength);
    return makeFarsPacket("DeviceDataPacket", 1, std::move(payload).take());
}

Bytes makeKeyboardLinkTail(const std::string& deviceUuid, const std::string& deviceType, int tailLength) {
    if (tailLength <= 0)
        return {};
    const auto targetLength = static_cast<std::size_t>(tailLength);
    Bytes tail;
    tail.reserve(targetLength);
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
    tail.resize(targetLength, '\0');
    return tail;
}

Bytes makeDeviceDataPlaintextForInnerBody(const Bytes& innerBody, std::uint32_t outerChannel, int innerRandomLength,
                                          int outerRandomLength, const Bytes& bootstrapKeyId, const Bytes& bootstrapKey,
                                          std::string* error) {
    return makeDeviceDataPlaintextForInnerBody(innerBody, outerChannel, innerRandomLength, outerRandomLength,
                                               bootstrapKeyId, bootstrapKey, {}, error);
}

Bytes makeDeviceDataPlaintextForInnerBody(const Bytes& innerBody, std::uint32_t outerChannel, int innerRandomLength,
                                          int outerRandomLength, const Bytes& bootstrapKeyId, const Bytes& bootstrapKey,
                                          const Bytes& kbdLinkTail, std::string* error) {
    if (innerBody.empty()) {
        setFlowProtocolError(error, "cannot wrap an empty inner packet");
        return {};
    }
    const Bytes innerPlaintext = wrapPacketBody(innerBody, innerRandomLength, error);
    if (innerPlaintext.empty())
        return {};

    const Bytes innerFrame = buildMarconiFrame(bootstrapKeyId, bootstrapKey, innerPlaintext, error);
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
    return buildMarconiFrame(sessionKeyId, sessionKey, plaintext, error);
}

Bytes makeClientConnectDeviceDataFrame(const std::string& hostName, std::uint32_t channel, const Bytes& bootstrapKeyId,
                                       const Bytes& bootstrapKey, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                       std::string* error) {
    const Bytes plaintext = makeDeviceDataPlaintextForInnerBody(makeClientDeviceConnectBody(hostName, channel), channel,
                                                                kServerConnectInnerPad, kServerConnectOuterPad,
                                                                bootstrapKeyId, bootstrapKey, error);
    if (plaintext.empty())
        return {};
    return buildMarconiFrame(sessionKeyId, sessionKey, plaintext, error);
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
    return buildMarconiFrame(sessionKeyId, sessionKey, plaintext, error);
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
    return buildMarconiFrame(sessionKeyId, sessionKey, plaintext, error);
}

Bytes makeRemoveFromFlowSettingsDeviceDataFrame(std::uint32_t localChannel, std::uint32_t peerChannel,
                                                std::uint32_t settingsCounter, const Bytes& bootstrapKeyId,
                                                const Bytes& bootstrapKey, const Bytes& kbdLinkTail,
                                                const Bytes& sessionKeyId, const Bytes& sessionKey,
                                                std::string* error) {
    const Bytes plaintext =
        makeDeviceDataPlaintextForInnerBody(makeRemoveFromFlowSettingsBody(localChannel, peerChannel, settingsCounter),
                                            flowSlotFromLocalChannel(localChannel), kSettingsInnerPad,
                                            kSettingsOuterPad, bootstrapKeyId, bootstrapKey, kbdLinkTail, error);
    if (plaintext.empty())
        return {};
    return buildMarconiFrame(sessionKeyId, sessionKey, plaintext, error);
}

Bytes makeSettingsDeviceDataFrameFromTemplateRows(const std::vector<SettingsRow>& templateRows,
                                                  const std::string& localHostName, std::uint32_t localChannel,
                                                  std::uint32_t localKeyboardChannel, const std::string& peerHostName,
                                                  std::uint32_t peerChannel, std::uint32_t peerKeyboardChannel,
                                                  std::uint32_t settingsCounter, bool peerEnabled, bool localEnabled,
                                                  const Bytes& bootstrapKeyId, const Bytes& bootstrapKey,
                                                  const Bytes& kbdLinkTail, const Bytes& sessionKeyId,
                                                  const Bytes& sessionKey, std::string* error) {
    const Bytes plaintext = makeDeviceDataPlaintextForInnerBody(
        makeSettingsBodyFromTemplateRows(templateRows, localHostName, localChannel, localKeyboardChannel, peerHostName,
                                         peerChannel, peerKeyboardChannel, settingsCounter, peerEnabled, localEnabled),
        flowSlotFromLocalChannel(localChannel), kSettingsInnerPad, kSettingsOuterPad, bootstrapKeyId, bootstrapKey,
        kbdLinkTail, error);
    if (plaintext.empty())
        return {};
    return buildMarconiFrame(sessionKeyId, sessionKey, plaintext, error);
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
    return buildMarconiFrame(sessionKeyId, sessionKey, plaintext, error);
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
    return buildMarconiFrame(sessionKeyId, sessionKey, plaintext, error);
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
    return buildMarconiFrame(sessionKeyId, sessionKey, plaintext, error);
}

Bytes makeGlobalSetOwnerFrame(const std::string& localHostName, const Bytes& sessionKeyId, const Bytes& sessionKey,
                              std::string* error) {
    return makeGlobalSetOwnerFrame(localHostName, SetOwnerPayload{"", 0, localHostName, 2}, sessionKeyId, sessionKey,
                                   error);
}

Bytes makeGlobalSetOwnerFrame(const std::string& senderHostName, const SetOwnerPayload& owner,
                              const Bytes& sessionKeyId, const Bytes& sessionKey, std::string* error) {
    const auto body = makeSetOwnerBody(owner);
    if (body.empty()) {
        setFlowProtocolError(error, "invalid SetOwner hostname");
        return {};
    }
    return makeWrappedMarconiFrame(makeGlobalDataBody(senderHostName, body), kGlobalSetOwnerPad, sessionKeyId,
                                   sessionKey, error);
}

Bytes makeHeartbeatFrame(std::int64_t lastReceivedPacketTime, std::int64_t currentTime, const Bytes& sessionKeyId,
                         const Bytes& sessionKey, std::string* error) {
    return makeWrappedMarconiFrame(buildHeartbeatBody(lastReceivedPacketTime, currentTime), kHeartbeatPad, sessionKeyId,
                                   sessionKey, error);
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
    return deviceInnerFrameWithIdentity(legacyProtocolIdentity(), devicePayload);
}

core::Result<Bytes> deviceInnerFrameWithIdentity(const ProtocolIdentity& context, const Bytes& devicePayload) {
    const auto& identity = context.device;
    if (devicePayload.size() < identity.size() || devicePayload.substr(0, identity.size()) != identity)
        return core::Error(core::ErrorCode::Protocol, "DeviceData payload identity invalid");

    WireCursor cursor(std::string_view(devicePayload).substr(identity.size()));
    static_cast<void>(cursor.be(4, "DeviceData channel truncated"));
    const auto marker = cursor.take(3, "DeviceData object marker invalid");
    if (!cursor.ok() || marker != std::string_view("\x03\x03\x02", 3))
        return core::Error(core::ErrorCode::Protocol, "DeviceData object marker invalid");

    static_cast<void>(cursor.sizeT("DeviceData total length truncated"));
    const std::uint8_t innerMarker = cursor.byte("DeviceData inner marker truncated");
    const std::uint64_t innerLength = cursor.sizeT("DeviceData inner length truncated");
    const std::uint64_t allocatorLength = cursor.sizeT("DeviceData allocator length truncated");
    if (const auto& err = cursor.error())
        return *err;
    if (innerMarker != 0x01)
        return core::Error(core::ErrorCode::Protocol, "DeviceData inner marker invalid");
    static_cast<void>(cursor.take(allocatorLength, "DeviceData allocator truncated"));
    const auto innerFrame = cursor.take(innerLength, "DeviceData inner frame truncated");
    return cursor.finish(Bytes(innerFrame));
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

    if (bootstrapKeyId.size() != kInnerFrameLenOffset)
        return {};

    const std::size_t pos = devicePayload.find(bootstrapKeyId);
    if (pos == Bytes::npos ||
        devicePayload.size() - pos < kInnerFrameLenOffset + kInnerFrameLenSize + kSettingsTailBytes)
        return {};

    const std::size_t lenPos = pos + kInnerFrameLenOffset;
    if (lenPos > static_cast<std::size_t>(std::numeric_limits<int>::max()))
        return {};
    const std::uint32_t innerFrameLen = readU32BeAt(devicePayload, static_cast<int>(lenPos));

    const std::size_t headerEnd = lenPos + kInnerFrameLenSize;
    if (innerFrameLen > devicePayload.size() - headerEnd - kSettingsTailBytes)
        return {};

    return devicePayload.substr(headerEnd + innerFrameLen, kSettingsTailBytes);
}

}  // namespace logi::flow::lib
