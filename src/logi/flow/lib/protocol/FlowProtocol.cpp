#include "logi/flow/lib/protocol/FlowProtocolInternal.hpp"
#include "logi/flow/lib/protocol/GlobalDataReassembler.hpp"
#include "logi/flow/lib/protocol/WireReader.hpp"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <exception>
#include <limits>
#include <span>
#include <string_view>
#include <utility>

namespace logi::flow::lib {

std::vector<DiscoveryTransmission> discoveryPresencePlan() {
    return {{DiscoveryRoute::Broadcast, DiscoveryKind::Initiate, 1, kDiscoveryPad},
            {DiscoveryRoute::Broadcast, DiscoveryKind::Beacon, 1, kBeaconPad, kBeaconTailBroadcast}};
}

std::vector<DiscoveryTransmission> discoveryReplyPlan(bool receivedOnDirectedPort, bool includeDirectedPeerReply) {
    if (receivedOnDirectedPort)
        return {{DiscoveryRoute::RequesterDirected, DiscoveryKind::Beacon, 1, kDiscoveryReplyDirectedBeaconPad,
                 kBeaconTailDirected},
                {DiscoveryRoute::RequesterDirected, DiscoveryKind::Ping, 1, kDiscoveryReplyDirectedPingPad}};

    std::vector<DiscoveryTransmission> reply{
        {DiscoveryRoute::Broadcast, DiscoveryKind::Beacon, 1, kDiscoveryReplyBroadcastBeaconPad, kBeaconTailBroadcast},
        {DiscoveryRoute::RequesterDiscovery, DiscoveryKind::Ping, 1, kDiscoveryReplyBroadcastPingPad}};
    if (includeDirectedPeerReply) {
        reply.push_back(
            {DiscoveryRoute::RequesterDirected, DiscoveryKind::Initiate, 1, kDiscoveryReplyPeerDiscoveryPad});
        reply.push_back({DiscoveryRoute::RequesterDirected, DiscoveryKind::Beacon, 1, kDiscoveryReplyPeerBeaconPad,
                         kBeaconTailDirected});
    }
    return reply;
}

Bytes encodeSizeT(std::uint64_t value) {
    WireWriter writer(encodedSizeTWidth(value));
    writer.sizeT(value);
    return std::move(writer).take();
}

std::uint64_t readEncodedSizeT(const Bytes& data, int offset, int* encodedLength) {
    if (offset < 0 || static_cast<std::size_t>(offset) >= data.size()) {
        if (encodedLength)
            *encodedLength = 0;
        return 0;
    }

    const std::size_t length = decodedSizeTWidth(byteAt(data, static_cast<std::size_t>(offset)));
    if (length > data.size() - static_cast<std::size_t>(offset)) {
        if (encodedLength)
            *encodedLength = 0;
        return 0;
    }
    WireCursor cursor(std::string_view(data).substr(static_cast<std::size_t>(offset), length));
    const std::uint64_t value = cursor.sizeT();
    if (!cursor.ok()) {
        if (encodedLength)
            *encodedLength = 0;
        return 0;
    }
    if (encodedLength)
        *encodedLength = static_cast<int>(length);
    return value;
}

std::uint32_t readU32BeAt(const Bytes& data, int offset) noexcept {
    return readNetworkValue<std::uint32_t>(data, offset).value_or(0);
}

Bytes wrapPlaintextWithFlags(const Bytes& body, int randomLength, std::uint8_t flags, std::string* error) {
    if (randomLength < 0 || randomLength > kPlaintextMaxRandomLength) {
        setFlowProtocolError(error, "random length out of range");
        return {};
    }

    Bytes random;
    if (randomLength > 0) {
        random = randomBytes(randomLength, error);
        if (std::cmp_not_equal(random.size(), randomLength))
            return {};
    }

    Bytes sessionHeaderBytes;
    if ((flags & kPlaintextFlagSessionHeader) != 0) {
        sessionHeaderBytes = randomBytes(static_cast<int>(kSessionHeaderSize), error);
        if (sessionHeaderBytes.size() != kSessionHeaderSize)
            return {};
    }

    WireWriter writer(kPlaintextHeaderSize + random.size() + sessionHeaderBytes.size() + body.size());
    writer.byte(static_cast<std::uint8_t>(randomLength));
    writer.byte(flags);
    writer.raw(random);
    writer.raw(sessionHeaderBytes);
    writer.raw(body);
    return std::move(writer).take();
}

Bytes wrapPlaintext(const Bytes& body, int randomLength, std::string* error) {
    return wrapPlaintextWithFlags(body, randomLength, 0, error);
}

namespace {
std::string currentExceptionMessage() {
    try {
        throw;
    } catch (const std::exception& ex) {
        return ex.what();
    } catch (...) {
        return "unknown exception";
    }
}
}

bool parseFarsPacket(const Bytes& body, std::string* klass, Bytes* payload) {
    auto result = parseFarsPacketResult(body);
    if (!result)
        return false;
    auto packet = std::move(result.value());
    if (klass)
        *klass = std::move(packet.klass);
    if (payload)
        *payload = std::move(packet.payload);
    return true;
}

core::Result<FarsPacket> parseFarsPacketResult(const Bytes& body) {
    if (body.size() < 8)
        return core::Error(core::ErrorCode::Protocol, "FARS packet too short");

    if (!body.starts_with("FARS"))
        return core::Error(core::ErrorCode::Protocol, "missing FARS magic");

    try {
        std::size_t cursor = 4;
        std::string klass;

        if (!readBoundedString(body, &cursor, 1024, &klass) || klass.empty())
            return core::Error(core::ErrorCode::Protocol, "FARS packet class missing");

        if (body.size() - cursor < 3)
            return core::Error(core::ErrorCode::Protocol, "FARS packet header truncated");

        cursor += 2;
        int width = 0;
        const auto length = readEncodedSizeT(body, static_cast<int>(cursor), &width);
        if (width <= 0)
            return core::Error(core::ErrorCode::Protocol, "FARS payload length truncated");
        cursor += static_cast<std::size_t>(width);

        if (length > body.size() - cursor)
            return core::Error(core::ErrorCode::Protocol, "FARS packet payload truncated");

        return FarsPacket{
            .klass = std::move(klass),
            .payload = body.substr(cursor, static_cast<std::size_t>(length)),
        };
    } catch (const std::exception& ex) {
        return core::Error(core::ErrorCode::Protocol, ex.what());
    } catch (...) {
        return core::Error(core::ErrorCode::Protocol, currentExceptionMessage());
    }
}

FrameReadStatus readOneFrame(Bytes* buffer, Bytes* frameBytes) {
    if (!buffer || !frameBytes)
        return FrameReadStatus::Invalid;

    if (buffer->size() < 36)
        return FrameReadStatus::Incomplete;

    const std::size_t frameLength = readU32BeAt(*buffer, 32);
    constexpr std::size_t overhead{8 + kAesGcmNonceBytes + kAesGcmTagBytes};
    if (frameLength <= overhead || frameLength > kMaxMarconiFrameBytes - 36)
        return FrameReadStatus::Invalid;

    if (buffer->size() >= 44) {
        const auto iv = readNetworkValue<std::uint16_t>(*buffer, 36);
        const auto ciphertext = readU32BeAt(*buffer, 38);
        const auto mac = readNetworkValue<std::uint16_t>(*buffer, 42);
        if (iv != kAesGcmNonceBytes || mac != kAesGcmTagBytes || ciphertext != frameLength - overhead)
            return FrameReadStatus::Invalid;
    }

    const auto total = frameLength + 36;
    if (buffer->size() < total)
        return FrameReadStatus::Incomplete;

    *frameBytes = buffer->substr(0, total);
    buffer->erase(0, total);
    return FrameReadStatus::Complete;
}

bool takeOneFrame(Bytes* buffer, Bytes* frameBytes) {
    return readOneFrame(buffer, frameBytes) == FrameReadStatus::Complete;
}

std::string extractPeerHostName(const Bytes& plaintext) {
    const auto offset = plaintextPacketOffset(plaintext);
    Bytes source = offset.has_value() ? plaintext.substr(static_cast<std::size_t>(offset.value())) : plaintext;
    std::string cleaned;
    cleaned.reserve(source.size());
    for (char c : source) {
        auto ch = u8(c);
        cleaned.push_back((ch >= 32 && ch <= 126) ? c : ' ');
    }
    std::string fallback;
    for (std::size_t i = 0; i < cleaned.size();) {
        while (i < cleaned.size() && !std::isalnum(static_cast<unsigned char>(cleaned[i])))
            ++i;
        std::size_t start = i;
        while (i < cleaned.size() &&
               (std::isalnum(static_cast<unsigned char>(cleaned[i])) || cleaned[i] == '_' || cleaned[i] == '-'))
            ++i;
        if (i - start < 3 || i - start > 64)
            continue;
        std::string token = cleaned.substr(start, i - start);
        const bool isProtocolToken = token == "FARS" || token == "LGt" || endsWithAscii(token, "Packet") ||
                                     token.find("X25519") != std::string::npos ||
                                     token.find("SHA2") != std::string::npos;
        if (isProtocolToken)
            continue;
        if (fallback.empty())
            fallback = token;
        if (token.find('-') != std::string::npos || startsWithAscii(lowerAscii(token), "desktop"))
            return token;
    }
    return fallback;
}

std::optional<std::uint32_t> extractDiscoveryFlowChannel(const Bytes& payload) {
    constexpr std::size_t kDeviceIdentityBytes{8};
    if (payload.size() < kDeviceIdentityBytes + sizeof(std::uint32_t))
        return std::nullopt;
    return readNetworkValue<std::uint32_t>(payload, static_cast<int>(kDeviceIdentityBytes));
}

std::optional<DiscoveryObservation> parseDiscoveryDatagram(const Bytes& datagram, const Bytes& bootstrapKeyId,
                                                           const Bytes& bootstrapKey) {
    Frame frame;
    if (!parseMarconiFrame(datagram, &frame, nullptr) || frame.keyId != bootstrapKeyId)
        return std::nullopt;

    Bytes plaintext;
    if (!decryptAesGcm(frame, bootstrapKey, &plaintext, nullptr))
        return std::nullopt;

    const auto offset = plaintextPacketOffset(plaintext);
    const Bytes body = offset.has_value() ? plaintext.substr(static_cast<std::size_t>(offset.value())) : plaintext;

    std::string packetClass;
    Bytes payload;
    if (!parseFarsPacket(body, &packetClass, &payload) || packetClass.empty())
        return std::nullopt;

    return DiscoveryObservation{
        .keyId = std::move(frame.keyId),
        .packetClass = std::move(packetClass),
        .hostName = extractPeerHostName(plaintext),
        .flowChannel = extractDiscoveryFlowChannel(payload),
    };
}

Bytes discoveryBodyWithIdentity(const ProtocolIdentity& identity, DiscoveryKind kind, const std::string& host,
                                std::uint32_t channel, std::uint8_t presence, const Bytes& beaconTail) {
    const bool initiate = kind == DiscoveryKind::Initiate;
    const auto tail = kind == DiscoveryKind::Ping ? hexToBytes("e9dd") : beaconTail;
    WireWriter payload(identity.device.size() + sizeof(std::uint32_t) + sizeof(std::uint8_t) +
                       (initiate ? 0 : encodedSizeTWidth(host.size()) + host.size() + tail.size()));
    payload.raw(identity.device);
    payload.be32(channel);
    if (!initiate)
        payload.string(host);
    payload.byte(presence);
    if (!initiate && !tail.empty())
        payload.raw(tail);
    return makeFarsPacket(initiate                        ? "InitiateDiscoveryPacket"
                          : kind == DiscoveryKind::Beacon ? "BeaconPacket"
                                                          : "PingPacket",
                          initiate ? 1 : 2, std::move(payload).take());
}

void setFlowProtocolError(std::string* error, std::string message) {
    if (error)
        *error = std::move(message);
}

Bytes defaultDeviceIdentity() {
    bool ok = false;
    return hexToBytes(std::string(kFallbackIdentityHex), &ok, nullptr);
}

Bytes makeDeviceIdentityFromUniq(std::string_view uniq) {
    std::string hex;
    hex.reserve(uniq.size());
    for (char c : uniq) {
        if (c == '-' || c == ':' || std::isspace(static_cast<unsigned char>(c)))
            continue;
        hex.push_back(c);
    }

    bool ok = false;
    const Bytes uniqBytes = hexToBytes(hex, &ok, nullptr);
    if (!ok || uniqBytes.size() < 4)
        return {};

    Bytes identity = defaultDeviceIdentity().substr(0, 4);
    identity.append(uniqBytes.substr(uniqBytes.size() - 4));
    return identity;
}

ProtocolIdentity makeProtocolIdentityForUniq(std::string_view uniq) {
    Bytes device = makeDeviceIdentityFromUniq(uniq);
    if (device.empty())
        device = defaultDeviceIdentity();
    return {std::move(device), {}};
}

Bytes makeFarsPacket(std::string_view packetClass, std::uint16_t version, const Bytes& payload) {
    WireWriter buffer(4 + encodedSizeTWidth(packetClass.size()) + packetClass.size() + sizeof(std::uint16_t) +
                      encodedSizeTWidth(payload.size()) + payload.size());
    buffer.raw("FARS");
    buffer.string(packetClass);
    buffer.be16(version);
    buffer.sizeT(payload.size());
    buffer.raw(payload);
    return std::move(buffer).take();
}

bool replacePacketHostAndResize(Bytes* body, const std::string& hostName, std::string* error) {
    const Bytes& newHost = hostName;
    if (!body || body->empty() || newHost.empty()) {
        setFlowProtocolError(error, "invalid hostname replacement");
        return false;
    }

    if (body->size() < 8 || !body->starts_with("FARS")) {
        setFlowProtocolError(error, "packet header not found");
        return false;
    }

    int classLengthSize = 0;
    const auto classLength = readEncodedSizeT(*body, 4, &classLengthSize);
    const std::size_t classPrefix = 4 + static_cast<std::size_t>(classLengthSize);
    if (classLengthSize <= 0 || classPrefix > body->size() || classLength > body->size() - classPrefix) {
        setFlowProtocolError(error, "packet class prefix invalid");
        return false;
    }
    const std::size_t cursor = classPrefix + static_cast<std::size_t>(classLength);
    if (body->size() - cursor <= 2) {
        setFlowProtocolError(error, "packet class prefix invalid");
        return false;
    }

    if (body->substr(cursor, 2) != Bytes("\0\1", 2)) {
        setFlowProtocolError(error, "packet version marker not found");
        return false;
    }

    const std::size_t sizeOffset = cursor;
    int oldPacketSizeLength = 0;
    if (!std::in_range<int>(sizeOffset + 2)) {
        setFlowProtocolError(error, "packet size offset overflow");
        return false;
    }
    readEncodedSizeT(*body, static_cast<int>(sizeOffset + 2), &oldPacketSizeLength);
    if (oldPacketSizeLength <= 0 || static_cast<std::size_t>(oldPacketSizeLength) > body->size() - (sizeOffset + 2)) {
        setFlowProtocolError(error, "packet size prefix invalid");
        return false;
    }

    const std::size_t payloadOffset = sizeOffset + 2 + static_cast<std::size_t>(oldPacketSizeLength);
    int oldHostLengthSize = 0;
    if (!std::in_range<int>(payloadOffset)) {
        setFlowProtocolError(error, "packet hostname offset overflow");
        return false;
    }
    const auto oldHostLength = readEncodedSizeT(*body, static_cast<int>(payloadOffset), &oldHostLengthSize);
    if (oldHostLengthSize <= 0 || static_cast<std::size_t>(oldHostLengthSize) > body->size() - payloadOffset ||
        oldHostLength > body->size() - payloadOffset - static_cast<std::size_t>(oldHostLengthSize)) {
        setFlowProtocolError(error, "packet hostname prefix invalid");
        return false;
    }

    body->replace(payloadOffset, static_cast<std::size_t>(oldHostLengthSize) + static_cast<std::size_t>(oldHostLength),
                  encodeSizeT(newHost.size()) + newHost);

    body->replace(sizeOffset + 2, oldPacketSizeLength, encodeSizeT(body->size() - payloadOffset));
    return true;
}

Bytes wrapPacketBody(const Bytes& body, int randomLength, std::string* error) {
    return wrapPlaintext(body, randomLength, error);
}

Bytes makeWrappedMarconiFrame(const Bytes& body, int randomLength, const Bytes& keyId, const Bytes& key,
                              std::string* error) {
    const Bytes plaintext = wrapPacketBody(body, randomLength, error);
    if (plaintext.empty())
        return {};
    return buildMarconiFrame(keyId, key, plaintext, error);
}

Bytes deviceConnectBodyWithIdentity(const ProtocolIdentity& identity, const char* packetClass,
                                    const std::string& hostName, std::uint32_t channel) {
    WireWriter payload(identity.device.size() + sizeof(std::uint32_t) + encodedSizeTWidth(hostName.size()) +
                       hostName.size());
    payload.raw(identity.device);
    payload.be32(channel);
    payload.string(hostName);
    return makeFarsPacket(packetClass, 1, std::move(payload).take());
}

std::optional<DeviceConnectInfo> deviceConnectWithIdentity(const ProtocolIdentity& context, const Bytes& payload) {
    const auto& identity = context.device;
    if (payload.size() < identity.size() + 5 || !payload.starts_with(identity))
        return std::nullopt;

    try {
        DeviceConnectInfo info;
        info.channel = readU32BeAt(payload, static_cast<int>(identity.size()));
        std::size_t cursor = identity.size() + 4;
        if (!readBoundedString(payload, &cursor, 64, &info.hostName) || info.hostName.empty() ||
            info.hostName.find_first_of("\r\n\0", 0, 3) != std::string::npos || cursor != payload.size())
            return std::nullopt;
        return info;
    } catch (...) {
        return std::nullopt;
    }
}

Bytes buildHeartbeatBody(std::int64_t lastReceivedPacketTime, std::int64_t currentTime) {
    WireWriter payload(2 * sizeof(std::uint64_t));
    payload.be64(static_cast<std::uint64_t>(lastReceivedPacketTime));
    payload.be64(static_cast<std::uint64_t>(currentTime));
    return makeFarsPacket("HeartbeatPacket", 1, std::move(payload).take());
}

Bytes makeInitiateFlowBody(std::uint32_t direction, float normalizedPosition) {
    if (!std::isfinite(normalizedPosition))
        return {};
    normalizedPosition = std::clamp(normalizedPosition, 0.0F, 1.0F);
    WireWriter payload(sizeof(std::uint32_t) + sizeof(float));
    payload.be32(direction);
    payload.be32(std::bit_cast<std::uint32_t>(normalizedPosition));
    return makeFarsPacket("InitiateFlowPacket", 1, std::move(payload).take());
}

Bytes makeSetCurrentHostBody(std::uint32_t channel) {
    WireWriter payload(sizeof(std::uint32_t));
    payload.be32(channel);
    return makeFarsPacket("SetCurrentHostPacket", 1, std::move(payload).take());
}

Bytes makeSetOwnerBody(const std::string& localHostName) {
    return makeSetOwnerBody(SetOwnerPayload{"", 0, localHostName, 2});
}

Bytes makeSetOwnerBody(const SetOwnerPayload& owner) {
    if (owner.previousHostName.size() > 1024 || owner.currentHostName.size() > 1024 ||
        owner.previousHostName.find('\0') != std::string::npos || owner.currentHostName.find('\0') != std::string::npos)
        return {};
    WireWriter payload(encodedSizeTWidth(owner.previousHostName.size()) + owner.previousHostName.size() + 1 +
                       encodedSizeTWidth(owner.currentHostName.size()) + owner.currentHostName.size() + 1);
    payload.string(owner.previousHostName);
    payload.byte(owner.previousOs);
    payload.string(owner.currentHostName);
    payload.byte(owner.currentOs);
    return makeFarsPacket("SetOwnerPacket", 1, std::move(payload).take());
}

core::Result<SetOwnerPayload> parseSetOwnerPayloadResult(const Bytes& payload) {
    if (payload.size() > 4096)
        return core::Error(core::ErrorCode::Protocol, "SetOwnerPacket exceeds limit");

    WireCursor cursor(payload);
    auto readHost = [&]() -> std::string {
        auto host = cursor.string(1024, "SetOwnerPacket host length invalid", "SetOwnerPacket host truncated");
        cursor.check(host.find('\0') == std::string::npos, "SetOwnerPacket host contains NUL");
        return host;
    };
    SetOwnerPayload parsed;
    parsed.previousHostName = readHost();
    parsed.previousOs = cursor.byte("SetOwnerPacket truncated");
    parsed.currentHostName = readHost();
    parsed.currentOs = cursor.byte("SetOwnerPacket truncated");
    cursor.requireEnd("SetOwnerPacket trailing bytes invalid");
    return cursor.finish(std::move(parsed));
}

Bytes makeGlobalDataBody(const std::string& hostName, const Bytes& innerBody) {
    const Bytes marker = hexToBytes("030302");
    WireWriter payload(encodedSizeTWidth(hostName.size()) + hostName.size() + marker.size() +
                       (encodedSizeTWidth(innerBody.size()) * 2) + 1 + encodedSizeTWidth(kDefaultAllocator.size()) +
                       kDefaultAllocator.size() + innerBody.size());
    payload.string(hostName);
    payload.raw(marker);
    payload.sizeT(innerBody.size());
    payload.byte(1);
    payload.sizeT(innerBody.size());
    payload.string(kDefaultAllocator);
    payload.raw(innerBody);
    return makeFarsPacket("GlobalDataPacket", 1, std::move(payload).take());
}

std::vector<Bytes> makeGlobalDataFrames(const std::string& hostName, const Bytes& innerBody, const Bytes& sessionKeyId,
                                        const Bytes& sessionKey, std::string* error, std::size_t fragmentPayloadBytes) {
    if (hostName.size() > kMaxGlobalDataHostBytes || innerBody.empty() || innerBody.size() > kMaxGlobalDataBytes ||
        fragmentPayloadBytes == 0 || fragmentPayloadBytes > kMaxGlobalDataBytes) {
        setFlowProtocolError(error, "invalid GlobalData host, body or fragment bound");
        return {};
    }
    const auto count = (innerBody.size() + fragmentPayloadBytes - 1) / fragmentPayloadBytes;
    if (count == 0 || count > kMaxGlobalDataFragments) {
        setFlowProtocolError(error, "GlobalData fragment count exceeds limit");
        return {};
    }

    std::vector<Bytes> frames;
    frames.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        const auto offset = index * fragmentPayloadBytes;
        const auto chunkSize = std::min(fragmentPayloadBytes, innerBody.size() - offset);
        const std::string_view chunk(innerBody.data() + offset, chunkSize);
        WireWriter payload(encodedSizeTWidth(hostName.size()) + hostName.size() + encodedSizeTWidth(index + 1) +
                           encodedSizeTWidth(count) + 1 + (encodedSizeTWidth(chunkSize) * 2) + 1 +
                           encodedSizeTWidth(kDefaultAllocator.size()) + kDefaultAllocator.size() + chunkSize);
        payload.string(hostName);
        payload.sizeT(index + 1);
        payload.sizeT(count);
        payload.byte(2);
        payload.sizeT(chunkSize);
        payload.sizeT(0);
        payload.sizeT(chunkSize);
        payload.string(kDefaultAllocator);
        payload.raw(chunk);
        const Bytes body = makeFarsPacket("GlobalDataPacket", 1, std::move(payload).take());
        const Bytes plaintext = wrapPacketBody(body, kClipboardGlobalPad, error);
        if (plaintext.empty()) {
            return {};
        }
        Bytes frame = buildMarconiFrame(sessionKeyId, sessionKey, plaintext, error);
        if (frame.empty())
            return {};
        frames.push_back(std::move(frame));
    }
    return frames;
}

bool parseGlobalDataPayload(const Bytes& payload, std::string* innerClass, Bytes* innerPayload,
                            std::string* ownerHostName) {
    auto result = parseGlobalDataPayloadResult(payload);
    if (!result)
        return false;
    auto parsed = std::move(result.value());
    if (innerClass)
        *innerClass = std::move(parsed.inner.klass);
    if (innerPayload)
        *innerPayload = std::move(parsed.inner.payload);
    if (ownerHostName)
        *ownerHostName = std::move(parsed.ownerHostName);
    return true;
}

core::Result<GlobalDataPayload> parseGlobalDataPayloadResult(const Bytes& payload) {
    GlobalDataReassembler reassembler;
    auto result = reassembler.accept(payload);
    if (!result)
        return result.error();
    auto& complete = result.value();
    if (!complete)
        return core::Error(core::ErrorCode::Protocol, "GlobalData single-fragment parser needs a complete packet");
    return std::move(*complete);
}

}
