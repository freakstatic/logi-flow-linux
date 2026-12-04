#include "logi/flow/lib/protocol/FlowProtocolInternal.hpp"

#include <limits>

namespace logi::flow::lib {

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

}
