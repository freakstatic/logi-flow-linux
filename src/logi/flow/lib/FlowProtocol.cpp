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

Bytes makeSettingsPayloadPrefix(std::uint32_t localChannel, std::uint32_t settingsCounter) {
    static const std::string kLayout = "horizontal";
    tutil::NetworkBuffer payload(deviceIdentity().size() + sizeof(tutil::ui32) + sizeof(tutil::ui32) +
                                 tutil::Serializer::Size(kLayout));
    payload.Write(deviceIdentity().data(), deviceIdentity().size());
    payload << static_cast<tutil::ui32>(flowSlotFromLocalChannel(localChannel))
            << static_cast<tutil::ui32>(settingsCounter) << kLayout;
    return bytesFromBuffer(payload);
}

}  // namespace

Bytes encodeSizeT(std::uint64_t value) {
    int bytes = 1;
    std::uint64_t tmp = value | 1;
    while (tmp >>= 7)
        ++bytes;

    Bytes out;
    out.reserve(static_cast<std::size_t>(bytes));
    std::uint64_t encoded = ((value << 1) | 1) << (bytes - 1);
    for (int i = 0; i < bytes; ++i) {
        out.push_back(static_cast<char>(encoded & 0xff));
        encoded >>= 8;
    }
    return out;
}

std::uint64_t readEncodedSizeT(const Bytes& data, int offset, int* encodedLength) {
    if (offset < 0 || offset >= static_cast<int>(data.size())) {
        if (encodedLength)
            *encodedLength = 0;
        return 0;
    }

    std::uint16_t value = std::uint16_t(byteAt(data, offset)) | 0x100;
    int trailing = 0;
    while ((value & 1) == 0) {
        ++trailing;
        value >>= 1;
    }
    const int length = trailing + 1;
    if (offset + length > static_cast<int>(data.size())) {
        if (encodedLength)
            *encodedLength = 0;
        return 0;
    }

    std::uint64_t encoded = 0;
    for (int i = 0; i < length; ++i)
        encoded |= std::uint64_t(byteAt(data, offset + i)) << (i * 8);
    if (encodedLength)
        *encodedLength = length;
    return encoded >> length;
}

void appendSizeT(Bytes* out, std::uint64_t value) {
    if (out)
        out->append(encodeSizeT(value));
}

void appendU32Be(Bytes* out, std::uint32_t value) {
    if (!out)
        return;
    out->push_back(static_cast<char>((value >> 24) & 0xff));
    out->push_back(static_cast<char>((value >> 16) & 0xff));
    out->push_back(static_cast<char>((value >> 8) & 0xff));
    out->push_back(static_cast<char>(value & 0xff));
}

std::uint32_t readU32BeAt(const Bytes& data, int offset) noexcept {
    if (offset < 0 || offset + 4 > static_cast<int>(data.size()))
        return 0;
    return (std::uint32_t(byteAt(data, offset)) << 24) | (std::uint32_t(byteAt(data, offset + 1)) << 16) |
           (std::uint32_t(byteAt(data, offset + 2)) << 8) | std::uint32_t(byteAt(data, offset + 3));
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
    return readU32BeAt(payload, 8);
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

std::optional<std::uint16_t> parseHexU16(std::string_view value) {
    std::uint32_t parsed = 0;
    const auto* first = value.data();
    const auto* last = value.data() + value.size();
    const auto result = std::from_chars(first, last, parsed, 16);
    if (result.ec != std::errc{} || result.ptr != last || parsed > 0xffffu)
        return std::nullopt;
    return static_cast<std::uint16_t>(parsed);
}

// --- deviceIdentity() is in the logi::flow::lib namespace (not anonymous) so that
//     all functions in this TU, including those in the anonymous namespace
//     above, can call it. The implementation reads from sysfs at first call
//     and caches the result.

Bytes readHidUniqFromSysfs() {
    // Scan /sys/class/hidraw for Logitech devices with HID_UNIQ.
    // Prefer mouse/master nodes over keyboard nodes: in the Windows captures,
    // the Flow identity suffix matches MX Master 3 UNIQ (4c-47-74-93), not MX Keys.
    struct Candidate {
        int priority = 0;
        Bytes uniq;
    };
    std::optional<Candidate> best;

    for (int i = 0; i < 32; ++i) {
        std::string sysfsPath = "/sys/class/hidraw/hidraw" + std::to_string(i) + "/device/uevent";
        std::ifstream uf(sysfsPath);
        if (!uf)
            continue;
        std::ostringstream ss;
        ss << uf.rdbuf();
        std::string uevent = ss.str();

        bool isLogitech = false;
        std::string uniq;
        std::string name;
        std::string line;
        std::istringstream iss(uevent);
        while (std::getline(iss, line)) {
            if (line.rfind("HID_ID=", 0) == 0) {
                std::string hidId = line.substr(7);
                std::vector<std::string> parts;
                std::stringstream hs(hidId);
                for (std::string p; std::getline(hs, p, ':');)
                    parts.push_back(p);
                if (parts.size() >= 2) {
                    isLogitech = parseHexU16(parts[1]) == kLogitechVendorId;
                }
            } else if (line.rfind("HID_NAME=", 0) == 0) {
                name = lowerAscii(line.substr(9));
            } else if (line.rfind("HID_UNIQ=", 0) == 0) {
                uniq = line.substr(9);
                while (!uniq.empty() && std::isspace(static_cast<unsigned char>(uniq.back())))
                    uniq.pop_back();
            }
        }
        if (!isLogitech || uniq.empty())
            continue;

        std::string hex = uniq;
        hex.erase(std::remove(hex.begin(), hex.end(), '-'), hex.end());
        hex.erase(std::remove(hex.begin(), hex.end(), ':'), hex.end());
        if (hex.empty())
            continue;

        bool ok = false;
        Bytes result = hexToBytes(hex, &ok, nullptr);
        if (!ok || result.empty())
            continue;

        int priority = 10;
        if (name.find("mouse") != std::string::npos || name.find("master") != std::string::npos)
            priority = 100;
        else if (name.find("keyboard") != std::string::npos || name.find("keys") != std::string::npos)
            priority = 50;

        if (!best || priority > best->priority)
            best = Candidate{priority, result};
    }

    return best ? best->uniq : Bytes{};
}

Bytes deviceIdentity() {
    // Build 8-byte device identity from the first Logitech HID device found on sysfs.
    // Identity format: 8 bytes = [4-byte prefix] + [4-byte UNIQ suffix].
    // The 4-byte UNIQ suffix comes from the HID_UNIQ sysfs attribute.
    // The 4-byte prefix is derived from HID++ DeviceInfo serial (queried by
    // FlowCli at runtime) or falls back to the capture-derived constant.
    // Since we cannot query HID++ here (that requires an open hidraw fd and
    // protocol logic in FlowCli), we use a deterministic prefix: first 4 bytes
    // of the fallback identity.
    static Bytes cached;
    static bool initialized = false;
    if (initialized)
        return cached;
    initialized = true;

    Bytes uniq = readHidUniqFromSysfs();
    if (uniq.size() >= 4) {
        // Use the first 4 bytes of the fallback identity as prefix (this will
        // be replaced at runtime by the HID++ DeviceInfo serial once the Flow
        // daemon starts and queries the device). Append the last 4 bytes of
        // the actual HID UNIQ as the suffix.
        bool ok = false;
        Bytes fallback = hexToBytes(std::string(kFallbackIdentityHex), &ok, nullptr);
        Bytes identity;
        if (ok && fallback.size() >= 4)
            identity.append(fallback.substr(0, 4));
        else
            appendU32Be(&identity, 0x0006b023u);
        identity.append(uniq.substr(uniq.size() - 4));
        cached = identity;
        return cached;
    }

    // No Logitech device found with UNIQ — use hardcoded fallback
    bool ok = false;
    cached = hexToBytes(std::string(kFallbackIdentityHex), &ok, nullptr);
    return cached;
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

void appendF32Be(Bytes* out, float value) {
    appendU32Be(out, std::bit_cast<std::uint32_t>(value));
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

Bytes makeSettingsBody(const std::string& localHostName, std::uint32_t localChannel, const std::string& peerHostName,
                       std::uint32_t peerChannel, std::uint32_t settingsCounter, bool peerEnabled, bool localEnabled,
                       std::uint32_t localKeyboardChannel, std::uint32_t peerKeyboardChannel) {
    logi::log::info(
        "flowproto SettingsPacket localHost=%s localChannel=%u localKeyboardChannel=%u "
        "peerHost=%s peerChannel=%u peerKeyboardChannel=%u counter=%u localEnabled=%u peerEnabled=%u",
        localHostName.c_str(), static_cast<unsigned>(localChannel), static_cast<unsigned>(localKeyboardChannel),
        peerHostName.c_str(), static_cast<unsigned>(peerChannel), static_cast<unsigned>(peerKeyboardChannel),
        static_cast<unsigned>(settingsCounter), localEnabled ? 1u : 0u, peerEnabled ? 1u : 0u);
    // Settled 2026-06-06 captures use a 22-byte state blob followed by a
    // heterogeneous row list:
    //   - compact local host row for channel 0 topologies
    //   - full rows: channel(u32be), keyboardChannel(u32be), host(len-prefixed), enabled(u8)
    // Settings rows use the same Flow channel values as DeviceConnect,
    // discovery, and SetCurrentHost.

    const bool includePeerRow = !peerHostName.empty();
    Bytes payload = makeSettingsPayloadPrefix(localChannel, settingsCounter);
    const bool keyboardChannelsUnknown = localKeyboardChannel == kUnsetChannel && peerKeyboardChannel == kUnsetChannel;
    const bool keyboardLinkEnabled = localKeyboardChannel != 0 && localKeyboardChannel != kUnsetChannel;
    if (keyboardChannelsUnknown) {
        payload.append(hexToBytes("010001010000ffffffffffffffff00000000ffffffff"));
    } else {
        payload.append(hexToBytes(keyboardLinkEnabled ? "0100010100010006b35b42c457360000000000000000"
                                                      : "0100010100000006b35b42c457360000000000000000"));
    }

    auto appendFullSettingsRow = [&](const std::string& hostName, bool enabled, std::uint32_t channel,
                                     std::uint32_t keyboardChannel) {
        const std::uint32_t rowChannel = flowSlotFromLocalChannel(channel);
        if (keyboardChannel == 0)
            keyboardChannel = rowChannel;
        appendU32Be(&payload, rowChannel);
        appendU32Be(&payload, keyboardChannel);
        appendSizeT(&payload, hostName.size());
        payload.append(hostName);
        payload.push_back(enabled ? 1 : 0);
    };

    if (localChannel == 0) {
        appendSizeT(&payload, localHostName.size());
        payload.append(localHostName);
        payload.push_back(localEnabled ? 1 : 0);

        if (includePeerRow) {
            for (std::uint32_t gapChannel = 1; gapChannel < peerChannel; ++gapChannel) {
                appendFullSettingsRow("", true, gapChannel, kUnsetChannel);
            }
            appendFullSettingsRow(peerHostName, peerEnabled, peerChannel, peerKeyboardChannel);
        }
    } else {
        appendFullSettingsRow(localHostName, localEnabled, localChannel, localKeyboardChannel);

        // Peer host row (only when we have valid peer info)
        if (includePeerRow)
            appendFullSettingsRow(peerHostName, peerEnabled, peerChannel, peerKeyboardChannel);
    }

    return makeFarsPacket("SettingsPacket", 1, payload);
}

Bytes makeSettingsBody(const std::string& localHostName, std::uint32_t localChannel, const std::string& peerHostName,
                       std::uint32_t peerChannel, std::uint32_t settingsCounter, bool peerEnabled, bool localEnabled,
                       std::uint32_t peerKeyboardChannel) {
    return makeSettingsBody(localHostName, localChannel, peerHostName, peerChannel, settingsCounter, peerEnabled,
                            localEnabled, defaultSettingsKeyboardChannel(localChannel), peerKeyboardChannel);
}

Bytes makeSettingsBodyFromTemplateRows(const std::vector<SettingsRow>& templateRows, const std::string& localHostName,
                                       std::uint32_t localChannel, std::uint32_t localKeyboardChannel,
                                       const std::string& peerHostName, std::uint32_t peerChannel,
                                       std::uint32_t peerKeyboardChannel, std::uint32_t settingsCounter,
                                       bool peerEnabled, bool localEnabled) {
    logi::log::info(
        "flowproto SettingsPacket localHost=%s localChannel=%u localKeyboardChannel=%u "
        "peerHost=%s peerChannel=%u peerKeyboardChannel=%u counter=%u localEnabled=%u peerEnabled=%u",
        localHostName.c_str(), static_cast<unsigned>(localChannel), static_cast<unsigned>(localKeyboardChannel),
        peerHostName.c_str(), static_cast<unsigned>(peerChannel), static_cast<unsigned>(peerKeyboardChannel),
        static_cast<unsigned>(settingsCounter), localEnabled ? 1u : 0u, peerEnabled ? 1u : 0u);

    const bool includePeerRow = !peerHostName.empty();
    Bytes payload = makeSettingsPayloadPrefix(localChannel, settingsCounter);
    const bool keyboardChannelsUnknown = localKeyboardChannel == kUnsetChannel && peerKeyboardChannel == kUnsetChannel;
    const bool keyboardLinkEnabled = localKeyboardChannel != 0 && localKeyboardChannel != kUnsetChannel;
    if (keyboardChannelsUnknown) {
        payload.append(hexToBytes("010001010000ffffffffffffffff00000000ffffffff"));
    } else {
        payload.append(hexToBytes(keyboardLinkEnabled ? "0100010100010006b35b42c457360000000000000000"
                                                      : "0100010100000006b35b42c457360000000000000000"));
    }

    auto appendCompactSettingsRow = [&](const std::string& hostName, bool enabled) {
        appendSizeT(&payload, hostName.size());
        payload.append(hostName);
        payload.push_back(enabled ? 1 : 0);
    };

    auto appendFullSettingsRow = [&](const std::string& hostName, bool enabled, std::uint32_t channel,
                                     std::uint32_t keyboardChannel) {
        const std::uint32_t rowChannel = flowSlotFromLocalChannel(channel);
        if (keyboardChannel == 0)
            keyboardChannel = rowChannel;
        appendU32Be(&payload, rowChannel);
        appendU32Be(&payload, keyboardChannel);
        appendSizeT(&payload, hostName.size());
        payload.append(hostName);
        payload.push_back(enabled ? 1 : 0);
    };

    bool wroteLocalCompactRow = false;
    bool wroteLocalFullRow = false;
    bool wrotePeerRow = false;
    for (const auto& row : templateRows) {
        if (row.isCompact) {
            if (row.hostName == localHostName) {
                appendCompactSettingsRow(localHostName, localEnabled);
                wroteLocalCompactRow = true;
            } else if (row.hostName == peerHostName) {
                appendCompactSettingsRow(peerHostName, peerEnabled);
            } else {
                appendCompactSettingsRow(row.hostName, row.enabled != 0);
            }
            continue;
        }

        if (row.channel == localChannel || (!row.hostName.empty() && row.hostName == localHostName)) {
            appendFullSettingsRow(localHostName, localEnabled, localChannel, localKeyboardChannel);
            wroteLocalFullRow = true;
            continue;
        }
        if (row.channel == peerChannel || (!row.hostName.empty() && row.hostName == peerHostName)) {
            appendFullSettingsRow(peerHostName, peerEnabled, peerChannel, peerKeyboardChannel);
            wrotePeerRow = true;
            continue;
        }

        appendFullSettingsRow(row.hostName, row.enabled != 0, row.channel, row.keyboardChannel);
    }

    if (!wroteLocalCompactRow && !wroteLocalFullRow) {
        if (localChannel == 0)
            appendCompactSettingsRow(localHostName, localEnabled);
        else
            appendFullSettingsRow(localHostName, localEnabled, localChannel, localKeyboardChannel);
    }
    if (includePeerRow && !wrotePeerRow)
        appendFullSettingsRow(peerHostName, peerEnabled, peerChannel, peerKeyboardChannel);

    return makeFarsPacket("SettingsPacket", 1, payload);
}

std::uint32_t settingsCounterFromPayload(const Bytes& payload, std::uint32_t fallback) {
    const auto identity = deviceIdentity();
    if (payload.size() < identity.size() + sizeof(tutil::ui32) * 2)
        return fallback;
    try {
        tutil::TenantReadBuffer reader(tutil::NetworkEndian, payload.data() + identity.size(),
                                       payload.size() - identity.size());
        tutil::ui32 channel = 0;
        tutil::ui32 settingsCounter = 0;
        reader >> channel >> settingsCounter;
        return settingsCounter;
    } catch (...) {
        return fallback;
    }
}

std::vector<SettingsRow> parseSettingsRows(const Bytes& payload) {
    std::vector<SettingsRow> rows;
    const auto identity = deviceIdentity();
    if (payload.size() < identity.size() + 8 || payload.substr(0, identity.size()) != identity)
        return rows;

    int rowsBaseOffset = 0;
    try {
        tutil::TenantReadBuffer reader(tutil::NetworkEndian, payload.data() + identity.size(),
                                       payload.size() - identity.size());
        tutil::ui32 channel = 0;
        tutil::ui32 settingsCounter = 0;
        std::string layout;
        reader >> channel >> settingsCounter >> layout;
        rowsBaseOffset = static_cast<int>(identity.size() + reader.GetDataConsumed());
    } catch (...) {
        return rows;
    }

    auto hostLooksReasonable = [&](int hostOffset, std::uint64_t hostLengthValue) {
        if (hostOffset < 0 || hostLengthValue == 0 || hostLengthValue > 64)
            return false;
        const auto offset = static_cast<std::size_t>(hostOffset);
        if (offset > payload.size() || hostLengthValue > payload.size() - offset)
            return false;

        const auto hostLength = static_cast<std::size_t>(hostLengthValue);
        for (std::size_t i = 0; i < hostLength; ++i) {
            const unsigned char c = byteAt(payload, offset + i);
            if (!(std::isalnum(c) || c == '-' || c == '_' || c == '.'))
                return false;
        }
        return true;
    };

    auto tryParseFullRow = [&](int rowOffset, SettingsRow* row, int* nextCursor) {
        if (!row || !nextCursor || rowOffset + 9 > static_cast<int>(payload.size()))
            return false;
        const std::uint32_t channel = readU32BeAt(payload, rowOffset);
        const std::uint32_t keyboardChannel = readU32BeAt(payload, rowOffset + 4);
        const bool validChannel = channel <= 8 || channel == kUnsetChannel;
        const bool validKeyboardChannel = keyboardChannel <= 8 || keyboardChannel == kUnsetChannel;
        if (!validChannel || !validKeyboardChannel)
            return false;

        int hostLengthBytes = 0;
        const auto hostLengthValue = readEncodedSizeT(payload, rowOffset + 8, &hostLengthBytes);
        const int hostOffset = rowOffset + 8 + hostLengthBytes;
        if (hostLengthBytes <= 0)
            return false;
        const bool emptyHost = hostLengthValue == 0;
        if (!emptyHost && !hostLooksReasonable(hostOffset, hostLengthValue))
            return false;

        const int enabledOffset = hostOffset + static_cast<int>(hostLengthValue);
        if (enabledOffset >= static_cast<int>(payload.size()))
            return false;
        const std::uint8_t enabled = static_cast<std::uint8_t>(payload[enabledOffset]);
        if (enabled > 1)
            return false;
        if (emptyHost) {
            row->channel = channel;
            row->keyboardChannel = keyboardChannel;
            row->hostName.clear();
            row->enabled = enabled;
            *nextCursor = enabledOffset + 1;
            return true;
        }

        row->channel = channel;
        row->keyboardChannel = keyboardChannel;
        row->hostName.assign(payload.data() + hostOffset, payload.data() + hostOffset + hostLengthValue);
        row->enabled = enabled;
        *nextCursor = enabledOffset + 1;
        return true;
    };

    auto tryParseCompactZeroRow = [&](int rowOffset, SettingsRow* row, int* nextCursor) {
        if (!row || !nextCursor || rowOffset >= static_cast<int>(payload.size()))
            return false;
        int hostLengthBytes = 0;
        const auto hostLengthValue = readEncodedSizeT(payload, rowOffset, &hostLengthBytes);
        const int hostOffset = rowOffset + hostLengthBytes;
        if (hostLengthBytes <= 0 || !hostLooksReasonable(hostOffset, hostLengthValue))
            return false;

        const int enabledOffset = hostOffset + static_cast<int>(hostLengthValue);
        if (enabledOffset >= static_cast<int>(payload.size()))
            return false;
        const std::uint8_t enabled = static_cast<std::uint8_t>(payload[enabledOffset]);
        if (enabled > 1)
            return false;

        row->channel = 0;
        row->keyboardChannel = 0;
        row->hostName.assign(payload.data() + hostOffset, payload.data() + hostOffset + hostLengthValue);
        row->enabled = enabled;
        row->isCompact = true;
        *nextCursor = enabledOffset + 1;
        return true;
    };

    auto tryParseCompactPeerRow = [&](int rowOffset, SettingsRow* row, int* nextCursor) {
        if (!row || !nextCursor || rowOffset + 5 > static_cast<int>(payload.size()))
            return false;
        const std::uint32_t channel = readU32BeAt(payload, rowOffset);
        const bool validChannel = channel <= 8 || channel == kUnsetChannel;
        if (!validChannel)
            return false;

        int hostLengthBytes = 0;
        const auto hostLengthValue = readEncodedSizeT(payload, rowOffset + 4, &hostLengthBytes);
        const int hostOffset = rowOffset + 4 + hostLengthBytes;
        if (hostLengthBytes <= 0 || !hostLooksReasonable(hostOffset, hostLengthValue))
            return false;

        const int enabledOffset = hostOffset + static_cast<int>(hostLengthValue);
        if (enabledOffset >= static_cast<int>(payload.size()))
            return false;
        const std::uint8_t enabled = static_cast<std::uint8_t>(payload[enabledOffset]);
        if (enabled > 1)
            return false;

        row->channel = channel;
        row->keyboardChannel = channel;
        row->hostName.assign(payload.data() + hostOffset, payload.data() + hostOffset + hostLengthValue);
        row->enabled = enabled;
        row->isCompact = true;
        *nextCursor = enabledOffset + 1;
        return true;
    };

    auto parseRowsAtOffset = [&](int startOffset, std::vector<SettingsRow>* parsedRows) {
        if (!parsedRows || startOffset < 0 || startOffset >= static_cast<int>(payload.size()))
            return false;
        std::vector<SettingsRow> candidateRows;
        int cursor = startOffset;
        while (cursor < static_cast<int>(payload.size())) {
            SettingsRow row;
            int nextCursor = cursor;
            if (tryParseFullRow(cursor, &row, &nextCursor) || tryParseCompactZeroRow(cursor, &row, &nextCursor) ||
                tryParseCompactPeerRow(cursor, &row, &nextCursor)) {
                if (!row.hostName.empty() || !row.isCompact)
                    candidateRows.push_back(row);
                cursor = nextCursor;
                continue;
            }
            if (cursor + 2 <= static_cast<int>(payload.size()) &&
                payload.substr(static_cast<std::size_t>(cursor), 2) == hexToBytes("0101")) {
                cursor += 2;
                continue;
            }
            break;
        }
        if (candidateRows.empty() || cursor != static_cast<int>(payload.size()))
            return false;
        *parsedRows = std::move(candidateRows);
        return true;
    };

    constexpr int kPreferredCompactSettingsStateBlobLength = 22;
    constexpr int kMinCompactSettingsStateBlobLength = 20;
    constexpr int kMaxCompactSettingsStateBlobLength = 28;
    std::vector<SettingsRow> bestRows;
    if (parseRowsAtOffset(rowsBaseOffset + kPreferredCompactSettingsStateBlobLength, &bestRows))
        rows = bestRows;

    for (int blobLength = kMinCompactSettingsStateBlobLength; blobLength <= kMaxCompactSettingsStateBlobLength;
         ++blobLength) {
        if (blobLength == kPreferredCompactSettingsStateBlobLength)
            continue;
        std::vector<SettingsRow> candidateRows;
        if (!parseRowsAtOffset(rowsBaseOffset + blobLength, &candidateRows))
            continue;
        if (candidateRows.size() > rows.size())
            rows = std::move(candidateRows);
    }

    return rows;
}

SettingsReplyPlan analyzeSettingsReplyPlan(const std::vector<SettingsRow>& rows, const std::string& localHostName,
                                           std::uint32_t localChannel, const std::string& peerHostName,
                                           std::uint32_t peerChannel) {
    SettingsReplyPlan plan;
    plan.localChannel = FlowChannelId(localChannel);
    plan.localKeyboardChannel = KeyboardChannelId(defaultSettingsKeyboardChannel(localChannel));
    plan.peerChannel = FlowChannelId(peerChannel);
    plan.peerKeyboardChannel = KeyboardChannelId(peerChannel);

    if (rows.empty()) {
        plan.action = SettingsReplyPlan::Action::Defer;
        return plan;
    }

    const bool removeFromFlow = std::all_of(rows.begin(), rows.end(), [](const SettingsRow& row) {
        return row.hostName.find("--remove-from-flow") != std::string::npos;
    });
    if (removeFromFlow) {
        plan.action = SettingsReplyPlan::Action::RemoveFromFlow;
        return plan;
    }

    bool sawCompactLocalRow = false;
    bool sawPlaceholderLocalLinkRow = false;
    bool sawPlaceholderPeerRow = false;
    bool sawPeerRow = false;
    std::uint32_t peerKeyboardChannelFromRows = peerChannel;
    for (const auto& row : rows) {
        if (row.isCompact && row.hostName == localHostName) {
            sawCompactLocalRow = true;
            continue;
        }
        if (!row.isCompact && row.hostName.empty() &&
            row.channel == defaultSettingsKeyboardChannel(localChannel) && row.keyboardChannel == kUnsetChannel) {
            sawPlaceholderLocalLinkRow = true;
            continue;
        }
        if (!row.isCompact && row.hostName == peerHostName && row.channel == peerChannel) {
            sawPeerRow = true;
            if (row.keyboardChannel == kUnsetChannel)
                sawPlaceholderPeerRow = true;
            else
                peerKeyboardChannelFromRows = row.keyboardChannel;
        }
    }
    if (sawCompactLocalRow && sawPlaceholderLocalLinkRow && sawPeerRow) {
        plan.action = SettingsReplyPlan::Action::Reply;
        plan.peerRowConfirmed = true;
        plan.peerKeyboardChannel = KeyboardChannelId(sawPlaceholderPeerRow ? peerChannel : peerKeyboardChannelFromRows);
        return plan;
    }

    int localRowCount = 0;
    for (const auto& row : rows) {
        if (row.hostName.empty() || row.hostName.find("--remove") != std::string::npos) {
            plan.action = SettingsReplyPlan::Action::Defer;
            return plan;
        }
        if (!row.isCompact && row.hostName == localHostName)
            ++localRowCount;
        const bool localKeyboardPlaceholder =
            row.hostName == localHostName && row.channel != kUnsetChannel && row.keyboardChannel == kUnsetChannel;
        if (localKeyboardPlaceholder) {
            plan.action = SettingsReplyPlan::Action::Defer;
            return plan;
        }
        if (row.hostName == localHostName)
            continue;

        const bool peerKeyboardPlaceholder =
            row.hostName == peerHostName && row.channel != kUnsetChannel && row.keyboardChannel == kUnsetChannel;
        if (row.channel == kUnsetChannel || (row.keyboardChannel == kUnsetChannel && !peerKeyboardPlaceholder)) {
            plan.action = SettingsReplyPlan::Action::Defer;
            return plan;
        }
    }
    plan.duplicateLocalRows = localRowCount > 1;

    for (const auto& row : rows) {
        if (!row.isCompact && row.hostName == peerHostName && row.channel != kUnsetChannel) {
            // Prefer the DeviceConnect channel when the peer sends stale
            // duplicate rows.
            if (row.channel == peerChannel) {
                plan.peerChannel = FlowChannelId(row.channel);
                plan.peerKeyboardChannel =
                    KeyboardChannelId(row.keyboardChannel == kUnsetChannel ? row.channel : row.keyboardChannel);
            }
            plan.peerRowConfirmed = true;
        }
    }

    plan.action = SettingsReplyPlan::Action::Reply;
    return plan;
}

Bytes buildHeartbeatBody(std::uint8_t counter) {
    return makeFarsPacket("HeartbeatPacket", 1, Bytes(1, static_cast<char>(counter)));
}

Bytes makeInitiateFlowBody(std::uint32_t direction, float normalizedPosition) {
    normalizedPosition = std::clamp(normalizedPosition, 0.0f, 1.0f);

    Bytes payload;
    appendU32Be(&payload, direction);
    appendF32Be(&payload, normalizedPosition);
    return makeFarsPacket("InitiateFlowPacket", 1, payload);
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
