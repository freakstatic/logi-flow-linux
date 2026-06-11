#include "logi/flow/lib/FlowProtocolInternal.hpp"

#include "core/Log.hpp"
#include "thekogans/packet/PlaintextHeader.h"
#include "thekogans/packet/Session.h"
#include "thekogans/util/Buffer.h"
#include "thekogans/util/GUID.h"
#include "thekogans/util/SerializableHeader.h"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <bit>
#include <cctype>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <span>
#include <sstream>
#include <string_view>

namespace logi::flow::lib {
namespace tpacket = thekogans::packet;
namespace tutil = thekogans::util;

// Forward declaration for runtime device identity (defined later in this TU).
Bytes deviceIdentity();

namespace {

Bytes bytesFromBuffer(const tutil::Buffer& buffer) {
    return Bytes(reinterpret_cast<const char*>(buffer.GetReadPtr()), buffer.GetDataAvailableForReading());
}

Bytes fallbackDeviceIdentity() {
    bool ok = false;
    return hexToBytes(std::string(kFallbackIdentityHex), &ok, nullptr);
}

std::mutex& deviceIdentityMutex() {
    static std::mutex mutex;
    return mutex;
}

std::optional<Bytes>& configuredDeviceIdentityStorage() {
    static std::optional<Bytes> identity;
    return identity;
}

template <typename T>
std::optional<T> readNetworkValue(const Bytes& data, int offset) noexcept {
    if (offset < 0 || offset + static_cast<int>(sizeof(T)) > static_cast<int>(data.size()))
        return std::nullopt;
    try {
        tutil::TenantReadBuffer reader(
            tutil::NetworkEndian,
            const_cast<char*>(data.data() + static_cast<std::size_t>(offset)),
            sizeof(T));
        T value{};
        reader >> value;
        return value;
    } catch (...) {
        return std::nullopt;
    }
}

}  // namespace

Bytes encodeSizeT(std::uint64_t value) {
    tutil::SizeT size(value);
    tutil::NetworkBuffer buffer(size.Size());
    buffer << size;
    return bytesFromBuffer(buffer);
}

std::uint64_t readEncodedSizeT(const Bytes& data, int offset, int* encodedLength) {
    if (offset < 0 || offset >= static_cast<int>(data.size())) {
        if (encodedLength)
            *encodedLength = 0;
        return 0;
    }

    const std::size_t length = tutil::SizeT::Size(byteAt(data, offset));
    if (offset + static_cast<int>(length) > static_cast<int>(data.size())) {
        if (encodedLength)
            *encodedLength = 0;
        return 0;
    }
    try {
        tutil::TenantReadBuffer buffer(tutil::NetworkEndian,
                                       const_cast<char*>(data.data() + static_cast<std::size_t>(offset)),
                                       length);
        tutil::SizeT size;
        buffer >> size;
        if (encodedLength)
            *encodedLength = static_cast<int>(length);
        return size.value;
    } catch (...) {
        if (encodedLength)
            *encodedLength = 0;
        return 0;
    }
}

std::uint32_t readU32BeAt(const Bytes& data, int offset) noexcept {
    return readNetworkValue<tutil::ui32>(data, offset).value_or(0);
}

Bytes wrapPlaintextWithFlags(const Bytes& body, int randomLength, std::uint8_t flags, std::string* error) {
    if (randomLength < 0 || randomLength > tpacket::PlaintextHeader::MAX_RANDOM_LENGTH) {
        setFlowProtocolError(error, "random length out of range");
        return {};
    }

    Bytes random = randomBytes(randomLength, error);
    if (static_cast<int>(random.size()) != randomLength)
        return {};

    Bytes sessionHeaderBytes;
    Bytes headerBytes;
    try {
        if ((flags & tpacket::PlaintextHeader::FLAGS_SESSION_HEADER) != 0) {
            const Bytes sequenceBytes = randomBytes(sizeof(std::uint64_t), error);
            if (sequenceBytes.size() != sizeof(std::uint64_t))
                return {};

            std::uint64_t sequenceNumber = 0;
            for (unsigned char byte : std::span<const unsigned char>(
                     reinterpret_cast<const unsigned char*>(sequenceBytes.data()), sequenceBytes.size())) {
                sequenceNumber = (sequenceNumber << 8) | byte;
            }

            tpacket::Session::Header sessionHeader(tutil::GUID::FromRandom(), sequenceNumber);
            tutil::NetworkBuffer sessionHeaderBuffer(tpacket::Session::Header::SIZE);
            sessionHeaderBuffer << sessionHeader;
            sessionHeaderBytes.assign(reinterpret_cast<const char*>(sessionHeaderBuffer.GetReadPtr()),
                                      sessionHeaderBuffer.GetDataAvailableForReading());
        }

        tpacket::PlaintextHeader plaintextHeader(static_cast<tutil::ui8>(randomLength), flags);
        tutil::NetworkBuffer headerBuffer(tpacket::PlaintextHeader::SIZE);
        headerBuffer << plaintextHeader;
        headerBytes.assign(reinterpret_cast<const char*>(headerBuffer.GetReadPtr()),
                           headerBuffer.GetDataAvailableForReading());
    } catch (const std::exception& ex) {
        setFlowProtocolError(error, ex.what());
        return {};
    } catch (...) {
        setFlowProtocolError(error, "failed to build packet headers");
        return {};
    }

    Bytes plaintext;
    plaintext.reserve(tpacket::PlaintextHeader::SIZE + random.size() + sessionHeaderBytes.size() + body.size());
    plaintext.append(headerBytes);
    plaintext.append(random);
    plaintext.append(sessionHeaderBytes);
    plaintext.append(body);
    return plaintext;
}

Bytes wrapPlaintext(const Bytes& body, int randomLength, std::string* error) {
    return wrapPlaintextWithFlags(body, randomLength, 0, error);
}

bool parseFarsPacket(const Bytes& body, FarsPacket* packet) {
    auto result = parseFarsPacketResult(body);
    if (!result)
        return false;
    if (packet)
        *packet = std::move(result.value());
    return true;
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

    if (body.substr(0, 4) != "FARS")
        return core::Error(core::ErrorCode::Protocol, "missing FARS magic");

    try {
        tutil::TenantReadBuffer buffer(
            tutil::NetworkEndian,
            body.data() + 4,
            body.size() - 4);
        tutil::SerializableHeader header;
        buffer >> header;
        if (header.type.empty())
            return core::Error(core::ErrorCode::Protocol, "FARS packet class missing");
        if (header.size > buffer.GetDataAvailableForReading())
            return core::Error(core::ErrorCode::Protocol, "FARS packet payload truncated");

        const auto* payloadPtr = reinterpret_cast<const char*>(buffer.GetReadPtr());
        return FarsPacket{
            std::move(header.type),
            Bytes(payloadPtr, static_cast<std::size_t>(header.size)),
        };
    } catch (const std::exception& ex) {
        return core::Error(core::ErrorCode::Protocol, ex.what());
    } catch (...) {
        return core::Error(core::ErrorCode::Protocol, "failed to parse FARS packet");
    }
}

bool takeOneFrame(Bytes* buffer, Bytes* frameBytes) {
    if (!buffer || !frameBytes || buffer->size() < 44)
        return false;
    Frame frame;
    if (!parseMarconiFrame(*buffer, &frame, nullptr)) {
        // Slow path: maybe the buffer is missing the first 32-byte keyId.
        // Try to read frameLength directly from byte 32 (big-endian u32).
        std::uint32_t frameLen = (std::uint32_t(u8((*buffer)[32])) << 24) | (std::uint32_t(u8((*buffer)[33])) << 16) |
                                 (std::uint32_t(u8((*buffer)[34])) << 8) | std::uint32_t(u8((*buffer)[35]));
        int total = int(frameLen) + 36;
        if (total <= 0 || int(buffer->size()) < total)
            return false;
        Bytes candidate = buffer->substr(0, total);
        if (!parseMarconiFrame(candidate, &frame, nullptr))
            return false;
        *frameBytes = candidate;
        buffer->erase(0, total);
        return true;
    }
    int total = int(frame.frameLength) + 36;
    if (int(buffer->size()) < total)
        return false;
    *frameBytes = buffer->substr(0, total);
    buffer->erase(0, total);
    return true;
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
    if (payload.size() < 12)
        return std::nullopt;
    const auto identity = deviceIdentity();
    if (payload.size() < identity.size() + sizeof(tutil::ui32))
        return std::nullopt;
    return readNetworkValue<tutil::ui32>(payload, static_cast<int>(identity.size()));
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

// nextFlowChannel() and flowSlotFromLocalChannel() are header-only constexpr.

Bytes buildDiscoveryBody(std::uint32_t channel, std::uint8_t presenceFlag) {
    tutil::NetworkBuffer payload(deviceIdentity().size() + sizeof(tutil::ui32) + sizeof(tutil::ui8));
    payload.Write(deviceIdentity().data(), deviceIdentity().size());
    payload << static_cast<tutil::ui32>(channel) << static_cast<tutil::ui8>(presenceFlag);
    return makeFarsPacket("InitiateDiscoveryPacket", 1, bytesFromBuffer(payload));
}

Bytes buildDiscoveryPlaintext(std::uint32_t channel, std::string* error, std::uint8_t presenceFlag, int randomLength) {
    return wrapPlaintext(buildDiscoveryBody(channel, presenceFlag), randomLength, error);
}

Bytes makeDiscoveryFrame(std::uint32_t channel, const Bytes& bootstrapKeyId, const Bytes& bootstrapKey,
                         std::string* error, std::uint8_t presenceFlag, int randomLength) {
    const Bytes plaintext = buildDiscoveryPlaintext(channel, error, presenceFlag, randomLength);
    if (plaintext.empty())
        return {};
    return buildMarconiFrame(bootstrapKeyId, bootstrapKey, plaintext, error);
}

Bytes buildBeaconBody(const std::string& hostName, std::uint32_t channel, std::uint8_t presenceFlag,
                      const Bytes& tail) {
    tutil::NetworkBuffer payload(deviceIdentity().size() + sizeof(tutil::ui32) + tutil::Serializer::Size(hostName) +
                                 sizeof(tutil::ui8) + tail.size());
    payload.Write(deviceIdentity().data(), deviceIdentity().size());
    payload << static_cast<tutil::ui32>(channel) << hostName << static_cast<tutil::ui8>(presenceFlag);
    if (!tail.empty())
        payload.Write(tail.data(), tail.size());
    return makeFarsPacket("BeaconPacket", 2, bytesFromBuffer(payload));
}

Bytes buildPingBody(const std::string& hostName, std::uint32_t channel, std::uint8_t presenceFlag) {
    const Bytes tail = hexToBytes("e9dd");
    tutil::NetworkBuffer payload(deviceIdentity().size() + sizeof(tutil::ui32) + tutil::Serializer::Size(hostName) +
                                 sizeof(tutil::ui8) + tail.size());
    payload.Write(deviceIdentity().data(), deviceIdentity().size());
    payload << static_cast<tutil::ui32>(channel) << hostName << static_cast<tutil::ui8>(presenceFlag);
    payload.Write(tail.data(), tail.size());
    return makeFarsPacket("PingPacket", 2, bytesFromBuffer(payload));
}

Bytes makeBeaconFrame(const std::string& hostName, std::uint32_t channel, const Bytes& bootstrapKeyId,
                      const Bytes& bootstrapKey, std::string* error, std::uint8_t presenceFlag, int randomLength,
                      const Bytes& tail) {
    return makeWrappedMarconiFrame(buildBeaconBody(hostName, channel, presenceFlag, tail), randomLength, bootstrapKeyId,
                                   bootstrapKey, error);
}

Bytes makePingFrame(const std::string& hostName, std::uint32_t channel, const Bytes& bootstrapKeyId,
                    const Bytes& bootstrapKey, std::string* error, std::uint8_t presenceFlag, int randomLength) {
    return makeWrappedMarconiFrame(buildPingBody(hostName, channel, presenceFlag), randomLength, bootstrapKeyId,
                                   bootstrapKey, error);
}

void setFlowProtocolError(std::string* error, std::string message) {
    if (error)
        *error = std::move(message);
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

    Bytes identity = fallbackDeviceIdentity().substr(0, 4);
    identity.append(uniqBytes.substr(uniqBytes.size() - 4));
    return identity;
}

void setConfiguredDeviceIdentity(Bytes identity) {
    std::lock_guard lock(deviceIdentityMutex());
    configuredDeviceIdentityStorage() = std::move(identity);
}

void clearConfiguredDeviceIdentity() {
    std::lock_guard lock(deviceIdentityMutex());
    configuredDeviceIdentityStorage().reset();
}

// --- deviceIdentity() is in the logi::flow::lib namespace (not anonymous) so that
//     all functions in this TU, including those in the anonymous namespace
//     above, can call it.

Bytes deviceIdentity() {
    std::lock_guard lock(deviceIdentityMutex());
    if (configuredDeviceIdentityStorage().has_value())
        return configuredDeviceIdentityStorage().value();
    return fallbackDeviceIdentity();
}

Bytes makeFarsPacket(std::string_view packetClass, std::uint16_t version, const Bytes& payload) {
    tutil::SerializableHeader header(std::string(packetClass), static_cast<tutil::ui16>(version), payload.size());
    tutil::NetworkBuffer buffer(4 + header.Size(true) + payload.size());
    buffer.Write("FARS", 4);
    buffer << header;
    if (!payload.empty())
        buffer.Write(payload.data(), payload.size());
    return Bytes(reinterpret_cast<const char*>(buffer.GetReadPtr()), buffer.GetDataAvailableForReading());
}

bool replacePacketHostAndResize(Bytes* body, const std::string& hostName, std::string* error) {
    const Bytes newHost = hostName;
    if (!body || body->empty() || newHost.empty()) {
        setFlowProtocolError(error, "invalid hostname replacement");
        return false;
    }

    if (body->size() < 8 || body->substr(0, 4) != "FARS") {
        setFlowProtocolError(error, "packet header not found");
        return false;
    }

    int classLengthSize = 0;
    const auto classLength = readEncodedSizeT(*body, 4, &classLengthSize);
    int cursor = 4 + classLengthSize + static_cast<int>(classLength);
    if (classLengthSize <= 0 || cursor + 2 >= static_cast<int>(body->size())) {
        setFlowProtocolError(error, "packet class prefix invalid");
        return false;
    }

    if (body->substr(static_cast<std::size_t>(cursor), 2) != Bytes("\0\1", 2)) {
        setFlowProtocolError(error, "packet version marker not found");
        return false;
    }

    const int sizeOffset = cursor;
    int oldPacketSizeLength = 0;
    readEncodedSizeT(*body, sizeOffset + 2, &oldPacketSizeLength);
    if (oldPacketSizeLength <= 0) {
        setFlowProtocolError(error, "packet size prefix invalid");
        return false;
    }

    const int payloadOffset = sizeOffset + 2 + oldPacketSizeLength;
    int oldHostLengthSize = 0;
    const auto oldHostLength = readEncodedSizeT(*body, payloadOffset, &oldHostLengthSize);
    if (oldHostLengthSize <= 0 ||
        payloadOffset + oldHostLengthSize + static_cast<int>(oldHostLength) > static_cast<int>(body->size())) {
        setFlowProtocolError(error, "packet hostname prefix invalid");
        return false;
    }

    body->replace(static_cast<std::size_t>(payloadOffset),
                  static_cast<std::size_t>(oldHostLengthSize) + static_cast<std::size_t>(oldHostLength),
                  encodeSizeT(newHost.size()) + newHost);

    Bytes newPacketSize;
    int newPacketSizeLength = oldPacketSizeLength;
    while (true) {
        const int payloadLength = static_cast<int>(body->size()) - (sizeOffset + 2 + newPacketSizeLength);
        newPacketSize = encodeSizeT(payloadLength);
        if (static_cast<int>(newPacketSize.size()) == newPacketSizeLength)
            break;
        newPacketSizeLength = static_cast<int>(newPacketSize.size());
    }

    body->replace(sizeOffset + 2, oldPacketSizeLength, newPacketSize);
    return true;
}

Bytes wrapPacketBodyWithFlags(const Bytes& body, int randomLength, std::uint8_t flags, std::string* error) {
    return wrapPlaintextWithFlags(body, randomLength, flags, error);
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

Bytes makeDeviceConnectBody(const char* packetClass, const std::string& hostName, std::uint32_t channel) {
    logi::log::info("flowproto %s host=%s channel=%u", packetClass, hostName.c_str(), static_cast<unsigned>(channel));
    tutil::NetworkBuffer payload(deviceIdentity().size() + sizeof(tutil::ui32) + tutil::Serializer::Size(hostName));
    payload.Write(deviceIdentity().data(), deviceIdentity().size());
    payload << static_cast<tutil::ui32>(channel) << hostName;
    return makeFarsPacket(packetClass, 1, bytesFromBuffer(payload));
}

Bytes makeClientDeviceConnectBody(const std::string& hostName, std::uint32_t channel) {
    return makeDeviceConnectBody("ClientDeviceConnectPacket", hostName, channel);
}

Bytes makeServerDeviceConnectBody(const std::string& hostName, std::uint32_t channel) {
    return makeDeviceConnectBody("ServerDeviceConnectPacket", hostName, channel);
}

std::optional<DeviceConnectInfo> parseDeviceConnectPayload(const Bytes& payload) {
    const auto identity = deviceIdentity();
    if (payload.size() < identity.size() + 5 || payload.substr(0, identity.size()) != identity)
        return std::nullopt;

    try {
        tutil::TenantReadBuffer buffer(tutil::NetworkEndian, payload.data() + identity.size(),
                                       payload.size() - identity.size());
        DeviceConnectInfo info;
        tutil::ui32 channel = 0;
        buffer >> channel >> info.hostName;
        info.channel = channel;
        return info;
    } catch (...) {
        return std::nullopt;
    }
}

Bytes buildHeartbeatBody(std::uint8_t counter) {
    return makeFarsPacket("HeartbeatPacket", 1, Bytes(1, static_cast<char>(counter)));
}

Bytes makeInitiateFlowBody(std::uint32_t direction, float normalizedPosition) {
    normalizedPosition = std::clamp(normalizedPosition, 0.0f, 1.0f);
    tutil::NetworkBuffer payload(sizeof(tutil::ui32) + sizeof(float));
    payload << static_cast<tutil::ui32>(direction) << std::bit_cast<tutil::ui32>(normalizedPosition);
    return makeFarsPacket("InitiateFlowPacket", 1, bytesFromBuffer(payload));
}

Bytes makeSetCurrentHostBody(std::uint32_t channel) {
    logi::log::info("flowproto SetCurrentHostPacket hostIndex=%u", static_cast<unsigned>(channel));
    std::fflush(stderr);
    tutil::NetworkBuffer payload(sizeof(tutil::ui32));
    payload << static_cast<tutil::ui32>(channel);
    return makeFarsPacket("SetCurrentHostPacket", 1, bytesFromBuffer(payload));
}

Bytes makeSetOwnerBody(const std::string& localHostName) {
    const Bytes prefix = hexToBytes("0100");
    tutil::NetworkBuffer payload(prefix.size() + tutil::Serializer::Size(localHostName) + sizeof(tutil::ui8));
    payload.Write(prefix.data(), prefix.size());
    payload << localHostName << static_cast<tutil::ui8>(1);
    return makeFarsPacket("SetOwnerPacket", 1, bytesFromBuffer(payload));
}

Bytes makeGlobalDataBody(const std::string& hostName, const Bytes& innerBody) {
    const Bytes marker = hexToBytes("030302");
    tutil::NetworkBuffer payload(
        tutil::Serializer::Size(hostName) + marker.size() + tutil::SizeT(innerBody.size()).Size() +
        sizeof(tutil::ui8) + tutil::SizeT(innerBody.size()).Size() + tutil::SizeT(kDefaultAllocator.size()).Size() +
        kDefaultAllocator.size() + innerBody.size());
    payload << hostName;
    payload.Write(marker.data(), marker.size());
    payload << tutil::SizeT(innerBody.size()) << static_cast<tutil::ui8>(1) << tutil::SizeT(innerBody.size())
            << tutil::SizeT(kDefaultAllocator.size());
    payload.Write(kDefaultAllocator.data(), kDefaultAllocator.size());
    payload.Write(innerBody.data(), innerBody.size());
    return makeFarsPacket("GlobalDataPacket", 1, bytesFromBuffer(payload));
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
    try {
        tutil::TenantReadBuffer reader(tutil::NetworkEndian, payload.data(), payload.size());
        std::string host;
        reader >> host;

        unsigned char marker[3] = {};
        if (reader.Read(marker, sizeof(marker)) != sizeof(marker) || std::memcmp(marker, "\x03\x03\x02", 3) != 0)
            return core::Error(core::ErrorCode::Protocol, "GlobalData object marker invalid");

        tutil::SizeT objectSize = 0;
        tutil::ui8 objectMarker = 0;
        tutil::SizeT innerLength = 0;
        tutil::SizeT allocatorLength = 0;
        reader >> objectSize >> objectMarker >> innerLength >> allocatorLength;
        if (objectMarker != 0x01)
            return core::Error(core::ErrorCode::Protocol, "GlobalData inner marker invalid");
        if (allocatorLength > reader.GetDataAvailableForReading())
            return core::Error(core::ErrorCode::Protocol, "GlobalData allocator truncated");
        reader.AdvanceReadOffset(allocatorLength);
        if (innerLength > reader.GetDataAvailableForReading())
            return core::Error(core::ErrorCode::Protocol, "GlobalData inner body truncated");

        const auto* innerPtr = reinterpret_cast<const char*>(reader.GetReadPtr());
        Bytes innerBody(innerPtr, static_cast<std::size_t>(innerLength));
        auto inner = parseFarsPacketResult(innerBody);
        if (!inner)
            return core::Error(core::ErrorCode::Protocol, inner.error().message());

        return GlobalDataPayload{std::move(host), std::move(inner.value())};
    } catch (const std::exception& ex) {
        return core::Error(core::ErrorCode::Protocol, ex.what());
    } catch (...) {
        return core::Error(core::ErrorCode::Protocol, "failed to parse GlobalData payload");
    }

}

}  // namespace logi::flow::lib
