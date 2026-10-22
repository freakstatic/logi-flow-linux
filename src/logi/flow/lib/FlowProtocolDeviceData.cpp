#include "logi/flow/lib/FlowProtocolInternal.hpp"
#include "thekogans/util/Buffer.h"

namespace logi::flow::lib {
namespace tutil = thekogans::util;
namespace {

constexpr int kClipboardDeviceDataInnerPad = 15;
constexpr int kClipboardDeviceDataOuterPad = 15;

}  // namespace

Bytes makeDeviceDataBody(const Bytes& innerFrame, std::uint32_t channel) {
    const Bytes marker = hexToBytes("030302");
    tutil::NetworkBuffer payload(deviceIdentity().size() + sizeof(tutil::ui32) + marker.size() +
                                 tutil::SizeT(innerFrame.size() + kDeviceDataTailLength).Size() + sizeof(tutil::ui8) +
                                 tutil::SizeT(innerFrame.size()).Size() +
                                 tutil::SizeT(kDefaultAllocator.size()).Size() + kDefaultAllocator.size() +
                                 innerFrame.size() + kDeviceDataTailLength);
    payload.Write(deviceIdentity().data(), deviceIdentity().size());
    payload << static_cast<tutil::ui32>(channel);
    payload.Write(marker.data(), marker.size());
    payload << tutil::SizeT(innerFrame.size() + kDeviceDataTailLength) << static_cast<tutil::ui8>(1)
            << tutil::SizeT(innerFrame.size()) << tutil::SizeT(kDefaultAllocator.size());
    payload.Write(kDefaultAllocator.data(), kDefaultAllocator.size());
    payload.Write(innerFrame.data(), innerFrame.size());
    const std::string zeroTail(kDeviceDataTailLength, '\0');
    payload.Write(zeroTail.data(), zeroTail.size());
    return makeFarsPacket("DeviceDataPacket", 1, bytesFromBuffer(payload));
}

Bytes makeDeviceDataBody(const Bytes& innerFrame, std::uint32_t channel, const Bytes& kbdLinkTail) {
    const Bytes marker = hexToBytes("030302");
    tutil::NetworkBuffer payload(deviceIdentity().size() + sizeof(tutil::ui32) + marker.size() +
                                 tutil::SizeT(innerFrame.size() + kDeviceDataTailLength).Size() + sizeof(tutil::ui8) +
                                 tutil::SizeT(innerFrame.size()).Size() +
                                 tutil::SizeT(kDefaultAllocator.size()).Size() + kDefaultAllocator.size() +
                                 innerFrame.size() + kDeviceDataTailLength);
    payload.Write(deviceIdentity().data(), deviceIdentity().size());
    payload << static_cast<tutil::ui32>(channel);
    payload.Write(marker.data(), marker.size());
    payload << tutil::SizeT(innerFrame.size() + kDeviceDataTailLength) << static_cast<tutil::ui8>(1)
            << tutil::SizeT(innerFrame.size()) << tutil::SizeT(kDefaultAllocator.size());
    payload.Write(kDefaultAllocator.data(), kDefaultAllocator.size());
    payload.Write(innerFrame.data(), innerFrame.size());
    if (kbdLinkTail.size() == static_cast<std::size_t>(kDeviceDataTailLength))
        payload.Write(kbdLinkTail.data(), kbdLinkTail.size());
    else {
        const std::string zeroTail(kDeviceDataTailLength, '\0');
        payload.Write(zeroTail.data(), zeroTail.size());
    }
    return makeFarsPacket("DeviceDataPacket", 1, bytesFromBuffer(payload));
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

    return wrapPacketBody(makeDeviceDataBody(innerFrame, outerChannel), outerRandomLength, error);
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
    const Bytes plaintext = makeDeviceDataPlaintextForInnerBody(
        makeRemoveFromFlowSettingsBody(localChannel, peerChannel, settingsCounter),
        flowSlotFromLocalChannel(localChannel), kSettingsInnerPad, kSettingsOuterPad, bootstrapKeyId, bootstrapKey,
        kbdLinkTail, error);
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

Bytes makeClipboardUpdateDeviceDataFrame(std::uint32_t channel, const std::string& hostName,
                                         const std::string& clipboardId, const std::vector<std::string>& formatNames,
                                         const Bytes& bootstrapKeyId, const Bytes& bootstrapKey,
                                         const Bytes& sessionKeyId, const Bytes& sessionKey, std::string* error) {
    const Bytes plaintext = makeDeviceDataPlaintextForInnerBody(
        makeClipboardUpdateBody(hostName, clipboardId, formatNames), channel, kClipboardDeviceDataInnerPad,
        kClipboardDeviceDataOuterPad, bootstrapKeyId, bootstrapKey, error);
    if (plaintext.empty())
        return {};
    return buildMarconiFrame(sessionKeyId, sessionKey, plaintext, error);
}

Bytes makeGetFormatDataDeviceDataFrame(std::uint32_t channel, const std::string& hostName,
                                       const std::string& clipboardId, const std::string& requestId,
                                       const std::string& formatName, const Bytes& bootstrapKeyId,
                                       const Bytes& bootstrapKey, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                       std::string* error) {
    const Bytes plaintext = makeDeviceDataPlaintextForInnerBody(
        makeGetFormatDataBody(hostName, clipboardId, requestId, formatName), channel, kClipboardDeviceDataInnerPad,
        kClipboardDeviceDataOuterPad, bootstrapKeyId, bootstrapKey, error);
    if (plaintext.empty())
        return {};
    return buildMarconiFrame(sessionKeyId, sessionKey, plaintext, error);
}

Bytes makeFormatDataDeviceDataFrame(std::uint32_t channel, const std::string& hostName, const std::string& clipboardId,
                                    const std::string& requestId, const std::string& formatName, const Bytes& data,
                                    const Bytes& bootstrapKeyId, const Bytes& bootstrapKey, const Bytes& sessionKeyId,
                                    const Bytes& sessionKey, std::string* error) {
    const Bytes plaintext = makeDeviceDataPlaintextForInnerBody(
        makeFormatDataBody(hostName, clipboardId, requestId, formatName, data), channel, kClipboardDeviceDataInnerPad,
        kClipboardDeviceDataOuterPad, bootstrapKeyId, bootstrapKey, error);
    if (plaintext.empty())
        return {};
    return buildMarconiFrame(sessionKeyId, sessionKey, plaintext, error);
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
    return makeGlobalSetOwnerFrame(localHostName, SetOwnerPayload{"", 0, localHostName, 2},
                                    sessionKeyId, sessionKey, error);
}

Bytes makeGlobalSetOwnerFrame(const std::string& senderHostName, const SetOwnerPayload& owner,
                              const Bytes& sessionKeyId, const Bytes& sessionKey, std::string* error) {
    const auto body = makeSetOwnerBody(owner);
    if (body.empty()) {
        setFlowProtocolError(error, "invalid SetOwner hostname");
        return {};
    }
    return makeWrappedMarconiFrame(makeGlobalDataBody(senderHostName, body),
                                    kGlobalSetOwnerPad, sessionKeyId, sessionKey, error);
}

Bytes makeHeartbeatFrame(std::int64_t lastReceivedPacketTime, std::int64_t currentTime,
                         const Bytes& sessionKeyId, const Bytes& sessionKey, std::string* error) {
    return makeWrappedMarconiFrame(buildHeartbeatBody(lastReceivedPacketTime, currentTime), kHeartbeatPad,
                                   sessionKeyId, sessionKey, error);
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
    const auto identity = deviceIdentity();
    if (devicePayload.size() < identity.size() || devicePayload.substr(0, identity.size()) != identity)
        return core::Error(core::ErrorCode::Protocol, "DeviceData payload identity invalid");

    try {
        tutil::TenantReadBuffer reader(tutil::NetworkEndian, devicePayload.data() + identity.size(),
                                       devicePayload.size() - identity.size());
        tutil::ui32 channel = 0;
        reader >> channel;

        unsigned char marker[3] = {};
        if (reader.Read(marker, sizeof(marker)) != sizeof(marker) || std::memcmp(marker, "\x03\x03\x02", 3) != 0)
            return core::Error(core::ErrorCode::Protocol, "DeviceData object marker invalid");

        tutil::SizeT totalLength = 0;
        tutil::ui8 innerMarker = 0;
        tutil::SizeT innerLength = 0;
        tutil::SizeT allocatorLength = 0;
        reader >> totalLength >> innerMarker >> innerLength >> allocatorLength;
        if (innerMarker != 0x01)
            return core::Error(core::ErrorCode::Protocol, "DeviceData inner marker invalid");
        if (allocatorLength > reader.GetDataAvailableForReading())
            return core::Error(core::ErrorCode::Protocol, "DeviceData allocator truncated");
        reader.AdvanceReadOffset(allocatorLength);
        if (innerLength > reader.GetDataAvailableForReading())
            return core::Error(core::ErrorCode::Protocol, "DeviceData inner frame truncated");

        const auto* innerFramePtr = reinterpret_cast<const char*>(reader.GetReadPtr());
        return Bytes(innerFramePtr, static_cast<std::size_t>(innerLength));
    } catch (const std::exception& ex) {
        return core::Error(core::ErrorCode::Protocol, ex.what());
    } catch (...) {
        return core::Error(core::ErrorCode::Protocol, currentExceptionMessage());
    }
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
