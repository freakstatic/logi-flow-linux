#include "logi/flow/lib/protocol/MarconiCrypto.hpp"

#include "logi/flow/lib/protocol/FlowProtocolInternal.hpp"
#include "thekogans/crypto/Cipher.h"
#include "thekogans/crypto/CiphertextHeader.h"
#include "thekogans/crypto/Curve25519.h"
#include "thekogans/crypto/FrameHeader.h"
#include "thekogans/crypto/ID.h"
#include "thekogans/crypto/OpenSSLInit.h"
#include "thekogans/crypto/SymmetricKey.h"
#include "thekogans/packet/PlaintextHeader.h"
#include "thekogans/packet/Session.h"
#include "thekogans/util/Exception.h"
#include "thekogans/util/RandomSource.h"

#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstring>
#include <fstream>
#include <iterator>
#include <span>
#include <sstream>
#include <string_view>

namespace logi::flow::lib {
namespace {

using ByteSpan = std::span<const unsigned char>;
namespace tcrypto = thekogans::crypto;
namespace tpacket = thekogans::packet;
namespace tutil = thekogans::util;

ByteSpan asBytes(std::string_view data) {
    return {reinterpret_cast<const unsigned char*>(data.data()), data.size()};
}

std::uint16_t be16(std::string_view data, std::size_t offset) {
    const auto bytes = asBytes(data);
    return (static_cast<std::uint16_t>(bytes[offset]) << 8) | static_cast<std::uint16_t>(bytes[offset + 1]);
}

std::uint32_t be32(std::string_view data, std::size_t offset) {
    const auto bytes = asBytes(data);
    return (static_cast<std::uint32_t>(bytes[offset]) << 24) | (static_cast<std::uint32_t>(bytes[offset + 1]) << 16) |
           (static_cast<std::uint32_t>(bytes[offset + 2]) << 8) | static_cast<std::uint32_t>(bytes[offset + 3]);
}

std::uint32_t read32(std::string_view data, std::size_t offset, bool littleEndian) {
    if (littleEndian) {
        const auto bytes = asBytes(data);
        return static_cast<std::uint32_t>(bytes[offset]) | (static_cast<std::uint32_t>(bytes[offset + 1]) << 8) |
               (static_cast<std::uint32_t>(bytes[offset + 2]) << 16) |
               (static_cast<std::uint32_t>(bytes[offset + 3]) << 24);
    }
    return be32(data, offset);
}

void appendBe16(Bytes* out, std::uint16_t value) {
    out->push_back(static_cast<char>((value >> 8) & 0xff));
    out->push_back(static_cast<char>(value & 0xff));
}

void appendBe32(Bytes* out, std::uint32_t value) {
    out->push_back(static_cast<char>((value >> 24) & 0xff));
    out->push_back(static_cast<char>((value >> 16) & 0xff));
    out->push_back(static_cast<char>((value >> 8) & 0xff));
    out->push_back(static_cast<char>(value & 0xff));
}

Bytes slice(std::string_view data, std::size_t offset, std::size_t length = std::string_view::npos) {
    if (offset >= data.size())
        return {};
    return Bytes(data.substr(offset, length));
}

std::string makeIpString(std::string_view packet, std::size_t offset) {
    std::ostringstream out;
    out << static_cast<unsigned>(byteAt(packet, offset)) << '.' << static_cast<unsigned>(byteAt(packet, offset + 1))
        << '.' << static_cast<unsigned>(byteAt(packet, offset + 2)) << '.'
        << static_cast<unsigned>(byteAt(packet, offset + 3));
    return out.str();
}

bool extractIpPayload(std::string_view packet, PcapPacket* out) {
    if (!out)
        return false;

    std::optional<std::size_t> ipOffset;
    if (packet.size() >= 34 && be16(packet, 12) == 0x0800) {
        ipOffset = 14;
    } else if (packet.size() >= 20) {
        // PktMon pcapng exports can wrap the original Ethernet/IP frame inside
        // a synthetic Ethernet frame with an unknown ethertype. Scan the early
        // bytes for a plausible IPv4 header instead of requiring ethertype
        // 0x0800 at byte 12.
        const auto scanLimit = std::min<std::size_t>(packet.size() - 20, 96);
        for (std::size_t offset = 0; offset <= scanLimit; ++offset) {
            const auto versionIhl = byteAt(packet, offset);
            if ((versionIhl >> 4) != 4)
                continue;
            const auto ihl = static_cast<std::size_t>(versionIhl & 0x0f) * 4;
            if (ihl < 20 || ihl > packet.size() - offset)
                continue;
            const auto totalLength = static_cast<std::size_t>(be16(packet, offset + 2));
            if (totalLength < ihl || totalLength > packet.size() - offset)
                continue;
            const auto protocol = byteAt(packet, offset + 9);
            if (protocol != 6 && protocol != 17)
                continue;
            ipOffset = offset;
            break;
        }
    }

    if (!ipOffset.has_value())
        return false;

    const auto versionIhl = byteAt(packet, ipOffset.value());
    if ((versionIhl >> 4) != 4)
        return false;

    const auto ihl = static_cast<std::size_t>(versionIhl & 0x0f) * 4;
    if (ihl < 20 || ihl > packet.size() - *ipOffset)
        return false;

    const auto totalLength = static_cast<std::size_t>(be16(packet, *ipOffset + 2));
    if (totalLength < ihl || totalLength > packet.size() - *ipOffset)
        return false;

    const auto protocol = byteAt(packet, ipOffset.value() + 9);
    const std::size_t bodyOffset = *ipOffset + ihl;
    const std::size_t bodyLength = totalLength - ihl;

    if (protocol == 17) {  // UDP
        if (bodyLength < 8)
            return false;
        const auto src = be16(packet, bodyOffset);
        const auto dst = be16(packet, bodyOffset + 2);
        const auto udpLength = static_cast<std::size_t>(be16(packet, bodyOffset + 4));
        if (udpLength < 8 || udpLength > bodyLength)
            return false;
        out->protocol = "udp";
        out->sourceAddress = makeIpString(packet, ipOffset.value() + 12);
        out->destinationAddress = makeIpString(packet, ipOffset.value() + 16);
        out->sourcePort = src;
        out->destinationPort = dst;
        out->payload = slice(packet, bodyOffset + 8, udpLength - 8);
        return true;
    }

    if (protocol == 6) {  // TCP
        if (bodyLength < 20)
            return false;
        const auto src = be16(packet, bodyOffset);
        const auto dst = be16(packet, bodyOffset + 2);
        const auto tcpHeaderLength = static_cast<std::size_t>((byteAt(packet, bodyOffset + 12) >> 4) & 0x0f) * 4;
        if (tcpHeaderLength < 20 || tcpHeaderLength > bodyLength)
            return false;
        out->protocol = "tcp";
        out->sourceAddress = makeIpString(packet, ipOffset.value() + 12);
        out->destinationAddress = makeIpString(packet, ipOffset.value() + 16);
        out->sourcePort = src;
        out->destinationPort = dst;
        out->payload = slice(packet, bodyOffset + tcpHeaderLength, bodyLength - tcpHeaderLength);
        return true;
    }

    return false;
}

bool readClassicPcapPackets(std::string_view data, std::vector<PcapPacket>* packets, std::string* error) {
    if (data.size() < 24) {
        if (error)
            *error = "pcap too short";
        return false;
    }

    const auto magic = data.substr(0, 4);
    const bool littleEndian = magic == hexToBytes("d4c3b2a1") || magic == hexToBytes("4d3cb2a1");
    const bool bigEndian = magic == hexToBytes("a1b2c3d4") || magic == hexToBytes("a1b23c4d");
    if (!littleEndian && !bigEndian) {
        if (error)
            *error = "unsupported pcap magic";
        return false;
    }

    std::size_t offset = 24;
    int number = 0;
    while (offset + 16 <= data.size()) {
        const auto capLen = read32(data, offset + 8, littleEndian);
        offset += 16;
        if (capLen > data.size() - offset)
            break;
        const auto packet = data.substr(offset, capLen);
        offset += capLen;
        ++number;

        PcapPacket parsed;
        parsed.number = number;
        if (extractIpPayload(packet, &parsed) && !parsed.payload.empty())
            packets->push_back(std::move(parsed));
    }

    return true;
}

bool readPcapngPackets(std::string_view data, std::vector<PcapPacket>* packets, std::string* error) {
    if (data.size() < 28) {
        if (error)
            *error = "pcapng too short";
        return false;
    }

    bool littleEndian = true;
    bool haveSection = false;
    std::size_t offset = 0;
    int number = 0;
    while (offset + 12 <= data.size()) {
        // The section header gives us byte order. Until then, assume little
        // endian for the block length, which is what Windows pktmon writes.
        const auto blockType = read32(data, offset, littleEndian);
        auto blockLength = read32(data, offset + 4, littleEndian);
        if (blockLength < 12 || blockLength > data.size() - offset) {
            const auto altLength = read32(data, offset + 4, !littleEndian);
            if (altLength < 12 || altLength > data.size() - offset)
                break;
            littleEndian = !littleEndian;
            blockLength = altLength;
        }

        if (blockType == 0x0a0d0d0a) {  // Section Header Block
            if (blockLength >= 16) {
                const auto bomLe = read32(data, offset + 8, true);
                const auto bomBe = read32(data, offset + 8, false);
                if (bomLe == 0x1a2b3c4d) {
                    littleEndian = true;
                    haveSection = true;
                } else if (bomBe == 0x1a2b3c4d) {
                    littleEndian = false;
                    haveSection = true;
                }
            }
        } else if (blockType == 0x00000006 && haveSection) {  // Enhanced Packet Block
            if (blockLength >= 32) {
                const auto capLen = read32(data, offset + 20, littleEndian);
                const std::size_t packetOffset = offset + 28;
                if (capLen <= data.size() - packetOffset && packetOffset + capLen <= offset + blockLength - 4) {
                    ++number;
                    PcapPacket parsed;
                    parsed.number = number;
                    if (extractIpPayload(data.substr(packetOffset, capLen), &parsed) && !parsed.payload.empty())
                        packets->push_back(std::move(parsed));
                }
            }
        }

        offset += blockLength;
    }

    return true;
}

// currentExceptionMessage and captureCurrentException are now shared
// via FlowProtocolInternal.hpp.

tcrypto::OpenSSLInit& ensureThekogansCryptoInit() {
    static tcrypto::OpenSSLInit init(true, static_cast<tutil::ui32>(tcrypto::OpenSSLInit::DEFAULT_ENTROPY_NEEDED),
                                     static_cast<tutil::ui64>(tcrypto::OpenSSLInit::DEFAULT_WORKING_SET_SIZE), nullptr,
                                     false, true);
    return init;
}

const EVP_MD* resolveDigest(const char* digestName, std::string* error) {
    const EVP_MD* md = EVP_get_digestbyname(digestName);
    if (!md) {
        if (error)
            *error = std::string("unknown digest: ") + digestName;
    }
    return md;
}

tcrypto::SymmetricKey::SharedPtr makeSymmetricKey(const Bytes& key, const Bytes* keyId, std::string* error) {
    if (key.size() != 32) {
        setFlowProtocolError(error, "AES-256-GCM key must be 32 bytes");
        return {};
    }

    try {
        ensureThekogansCryptoInit();
        if (keyId) {
            if (keyId->size() != tcrypto::ID::SIZE) {
                setFlowProtocolError(error, "Marconi key id must be 32 bytes");
                return {};
            }
            const tcrypto::ID id = tcrypto::ID::FromHexString(bytesToHex(*keyId));
            return tcrypto::SymmetricKey::SharedPtr(new tcrypto::SymmetricKey(key.data(), key.size(), id));
        }
        return tcrypto::SymmetricKey::SharedPtr(new tcrypto::SymmetricKey(key.data(), key.size()));
    } catch (...) {
        captureCurrentException(error, "failed to construct symmetric key");
        return {};
    }
}

Bytes copySymmetricKeyBytes(const tcrypto::SymmetricKey::SharedPtr& key) {
    Bytes out(key->GetKeyLength(), '\0');
    std::memcpy(out.data(), key->Get(), out.size());
    return out;
}

Bytes copyCryptoIdBytes(const tcrypto::ID& id) {
    return Bytes(reinterpret_cast<const char*>(id.data), tcrypto::ID::SIZE);
}

}  // namespace

Bytes hexToBytes(std::string hex, bool* ok, std::string* error) {
    std::erase_if(hex, [](unsigned char ch) { return std::isspace(ch) || ch == ':' || ch == '_' || ch == '-'; });
    if (hex.size() >= 2 && hex[0] == '0' && (hex[1] == 'x' || hex[1] == 'X'))
        hex.erase(0, 2);

    if (hex.size() % 2 != 0) {
        if (ok)
            *ok = false;
        setFlowProtocolError(error, "hex string has odd length");
        return {};
    }

    Bytes out;
    out.reserve(hex.size() / 2);
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        unsigned int byte = 0;
        const char* first = hex.data() + i;
        const char* last = first + 2;
        const auto result = std::from_chars(first, last, byte, 16);
        if (result.ec != std::errc{} || result.ptr != last || byte > 0xff) {
            if (ok)
                *ok = false;
            if (error)
                *error = "invalid hex byte at offset " + std::to_string(i);
            return {};
        }
        out.push_back(static_cast<char>(byte));
    }

    if (ok)
        *ok = true;
    return out;
}

std::string bytesToHex(const Bytes& data) {
    static constexpr std::array<char, 16> digits{'0', '1', '2', '3', '4', '5', '6', '7',
                                                 '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
    std::string out;
    out.reserve(data.size() * 2);
    for (const auto byte : asBytes(data)) {
        out.push_back(digits[byte >> 4]);
        out.push_back(digits[byte & 0x0f]);
    }
    return out;
}

Bytes deriveFromSecretAndSalt(const Bytes& secret, const Bytes& salt, int keyLength, int count, const char* digestName,
                              std::string* error) {
    if (secret.empty() || keyLength <= 0 || count <= 0) {
        setFlowProtocolError(error, "secret, key length, and count must be non-zero");
        return {};
    }

    const EVP_MD* md = resolveDigest(digestName, error);
    if (!md)
        return {};

    try {
        ensureThekogansCryptoInit();
        const auto derived = tcrypto::SymmetricKey::FromSecretAndSalt(
            secret.data(), secret.size(), salt.empty() ? nullptr : salt.data(), salt.size(), keyLength, md, count);
        return copySymmetricKeyBytes(derived);
    } catch (...) {
        captureCurrentException(error, "FromSecretAndSalt failed");
        return {};
    }
}

bool parseMarconiFrame(const Bytes& payload, Frame* frame, std::string* error) {
    if (!frame)
        return false;
    if (payload.size() < tcrypto::FrameHeader::SIZE + tcrypto::CiphertextHeader::SIZE + 1) {
        setFlowProtocolError(error, "payload too short for Marconi frame");
        return false;
    }
    try {
        tutil::TenantReadBuffer buffer(tutil::NetworkEndian, payload.data(), payload.size());
        tcrypto::FrameHeader frameHeader;
        tcrypto::CiphertextHeader ciphertextHeader;
        buffer >> frameHeader >> ciphertextHeader;

        const std::size_t frameHeaderSize = tcrypto::FrameHeader::SIZE;
        const std::size_t ciphertextHeaderSize = tcrypto::CiphertextHeader::SIZE;
        const std::size_t framePayloadLength = payload.size() - frameHeaderSize;
        if (framePayloadLength != frameHeader.ciphertextLength || framePayloadLength < ciphertextHeaderSize) {
            setFlowProtocolError(error, "invalid frame lengths");
            return false;
        }

        const std::size_t contentLength = framePayloadLength - ciphertextHeaderSize;
        const std::size_t ivLength = ciphertextHeader.ivLength;
        const std::size_t ciphertextLength = ciphertextHeader.ciphertextLength;
        const std::size_t macLength = ciphertextHeader.macLength;
        if (ivLength != kAesGcmNonceBytes || macLength != kAesGcmTagBytes || ciphertextLength == 0 ||
            ivLength > contentLength || macLength > contentLength - ivLength ||
            ciphertextLength != contentLength - ivLength - macLength) {
            setFlowProtocolError(error, "invalid frame lengths or AES-GCM parameters");
            return false;
        }

        Frame parsed;
        parsed.keyId = copyCryptoIdBytes(frameHeader.keyId);
        parsed.frameLength = frameHeader.ciphertextLength;
        parsed.ivLength = ciphertextHeader.ivLength;
        parsed.ciphertextLength = ciphertextHeader.ciphertextLength;
        parsed.macLength = ciphertextHeader.macLength;

        const auto* noncePtr = reinterpret_cast<const char*>(buffer.GetReadPtr());
        parsed.nonce.assign(noncePtr, noncePtr + parsed.ivLength);
        buffer.AdvanceReadOffset(parsed.ivLength);

        const auto* ciphertextPtr = reinterpret_cast<const char*>(buffer.GetReadPtr());
        parsed.ciphertext.assign(ciphertextPtr, ciphertextPtr + parsed.ciphertextLength);
        buffer.AdvanceReadOffset(parsed.ciphertextLength);

        const auto* tagPtr = reinterpret_cast<const char*>(buffer.GetReadPtr());
        parsed.tag.assign(tagPtr, tagPtr + parsed.macLength);

        *frame = std::move(parsed);
        return true;
    } catch (...) {
        return captureCurrentException(error, "invalid Marconi frame");
    }
}

bool decryptAesGcm(const Frame& frame, const Bytes& key, Bytes* plaintext, std::string* error) {
    if (!plaintext)
        return false;
    if (frame.ivLength != kAesGcmNonceBytes || frame.macLength != kAesGcmTagBytes ||
        frame.nonce.size() != frame.ivLength || frame.ciphertext.empty() ||
        frame.ciphertext.size() != frame.ciphertextLength || frame.tag.size() != frame.macLength) {
        setFlowProtocolError(error, "invalid frame lengths or AES-GCM parameters");
        return false;
    }
    auto symmetricKey = makeSymmetricKey(key, nullptr, error);
    if (!symmetricKey)
        return false;

    Bytes ciphertextBlob;
    ciphertextBlob.reserve(8 + frame.nonce.size() + frame.ciphertext.size() + frame.tag.size());
    appendBe16(&ciphertextBlob, frame.ivLength);
    appendBe32(&ciphertextBlob, frame.ciphertextLength);
    appendBe16(&ciphertextBlob, frame.macLength);
    ciphertextBlob.append(frame.nonce);
    ciphertextBlob.append(frame.ciphertext);
    ciphertextBlob.append(frame.tag);

    try {
        ensureThekogansCryptoInit();
        tcrypto::Cipher cipher(symmetricKey, EVP_aes_256_gcm());
        const auto decrypted =
            cipher.Decrypt(ciphertextBlob.data(), ciphertextBlob.size(), nullptr, 0, false, tutil::NetworkEndian);
        *plaintext =
            Bytes(reinterpret_cast<const char*>(decrypted->GetReadPtr()), decrypted->GetDataAvailableForReading());
        return true;
    } catch (...) {
        return captureCurrentException(error, "AES-GCM decrypt/authentication failed");
    }
}

std::optional<int> plaintextPacketOffset(const Bytes& plaintext) noexcept {
    if (plaintext.size() < tpacket::PlaintextHeader::SIZE)
        return std::nullopt;
    try {
        tutil::TenantReadBuffer buffer(tutil::NetworkEndian, plaintext.data(), plaintext.size());
        tpacket::PlaintextHeader header;
        buffer >> header;
        int offset = static_cast<int>(tpacket::PlaintextHeader::SIZE + header.randomLength);
        if ((header.flags & tpacket::PlaintextHeader::FLAGS_SESSION_HEADER) != 0)
            offset += static_cast<int>(tpacket::Session::Header::SIZE);
        if (static_cast<std::size_t>(offset) > plaintext.size())
            return std::nullopt;
        return offset;
    } catch (...) {
        return std::nullopt;
    }
}

std::string packetClassName(const Bytes& plaintext) {
    const auto offset = plaintextPacketOffset(plaintext);
    if (!offset.has_value())
        return {};

    const auto packet = std::string_view(plaintext).substr(static_cast<std::size_t>(offset.value()));
    const auto fars = packet.find("FARS");
    if (fars == std::string_view::npos)
        return {};

    const auto window = packet.substr(fars, std::min<std::size_t>(180, packet.size() - fars));
    const auto packetSuffix = window.find("Packet");
    if (packetSuffix == std::string_view::npos)
        return {};

    std::size_t begin = packetSuffix;
    while (begin > 0) {
        const unsigned char ch = static_cast<unsigned char>(window[begin - 1]);
        if (!std::isalnum(ch) && ch != '_' && ch != ':')
            break;
        --begin;
    }
    const std::size_t end = packetSuffix + std::string_view("Packet").size();
    if (begin == packetSuffix)
        return {};
    return std::string(window.substr(begin, end - begin));
}

Bytes buildMarconiFrame(const Bytes& keyId, const Bytes& key, const Bytes& plaintext, std::string* error) {
    if (keyId.size() != 32 || key.size() != 32) {
        setFlowProtocolError(error, "keyId/key lengths are invalid");
        return {};
    }
    if (plaintext.empty()) {
        setFlowProtocolError(error, "plaintext must be non-empty");
        return {};
    }

    auto symmetricKey = makeSymmetricKey(key, &keyId, error);
    if (!symmetricKey)
        return {};

    try {
        ensureThekogansCryptoInit();
        tcrypto::Cipher cipher(symmetricKey, EVP_aes_256_gcm());
        const auto frame = cipher.EncryptAndFrame(plaintext.data(), plaintext.size(), nullptr, 0);
        return Bytes(reinterpret_cast<const char*>(frame->GetReadPtr()), frame->GetDataAvailableForReading());
    } catch (...) {
        captureCurrentException(error, "AES-GCM encrypt failed");
        return {};
    }
}

X25519KeyPair generateX25519KeyPair(std::string* error) {
    X25519KeyPair pair;
    try {
        ensureThekogansCryptoInit();
        pair.privateKey.resize(tcrypto::X25519::PRIVATE_KEY_LENGTH);
        pair.publicKey.resize(tcrypto::X25519::PUBLIC_KEY_LENGTH);
        tcrypto::X25519::CreateKey(reinterpret_cast<tutil::ui8*>(pair.privateKey.data()));
        tcrypto::X25519::GetPublicKey(reinterpret_cast<const tutil::ui8*>(pair.privateKey.data()),
                                      reinterpret_cast<tutil::ui8*>(pair.publicKey.data()));
    } catch (...) {
        captureCurrentException(error, "failed to generate X25519 keypair");
        pair.privateKey.clear();
        pair.publicKey.clear();
    }
    return pair;
}

Bytes deriveX25519SharedSecret(const Bytes& privateKey, const Bytes& peerPublicKey, std::string* error) {
    if (privateKey.size() != 32 || peerPublicKey.size() != 32) {
        setFlowProtocolError(error, "X25519 private/public keys must be 32 bytes");
        return {};
    }

    try {
        ensureThekogansCryptoInit();
        Bytes secret(tcrypto::X25519::SHARED_SECRET_LENGTH, '\0');
        tcrypto::X25519::ComputeSharedSecret(reinterpret_cast<const tutil::ui8*>(privateKey.data()),
                                             reinterpret_cast<const tutil::ui8*>(peerPublicKey.data()),
                                             reinterpret_cast<tutil::ui8*>(secret.data()));
        return secret;
    } catch (...) {
        captureCurrentException(error, "X25519 derive failed");
        return {};
    }
}

Bytes randomBytes(int length, std::string* error) {
    if (length <= 0) {
        setFlowProtocolError(error, "random length must be positive");
        return {};
    }
    try {
        Bytes out(static_cast<std::size_t>(length), '\0');
        const std::size_t generated =
            tutil::RandomSource::Instance()->GetSeedOrBytes(out.data(), static_cast<std::size_t>(length));
        if (generated != static_cast<std::size_t>(length)) {
            setFlowProtocolError(error, "RandomSource returned too few bytes");
            return {};
        }
        return out;
    } catch (...) {
        captureCurrentException(error, "random source failed");
        return {};
    }
}

bool readPcapPackets(const std::string& path, std::vector<PcapPacket>* packets, std::string* error) {
    if (!packets)
        return false;
    packets->clear();

    std::ifstream file(path, std::ios::binary);
    if (!file) {
        if (error)
            *error = "failed to open " + path;
        return false;
    }
    Bytes data(std::istreambuf_iterator<char>(file), {});
    if (data.size() < 24) {
        setFlowProtocolError(error, "pcap too short");
        return false;
    }

    if (data.substr(0, 4) == hexToBytes("0a0d0d0a"))
        return readPcapngPackets(data, packets, error);

    std::string classicError;
    if (readClassicPcapPackets(data, packets, &classicError))
        return true;

    if (error)
        *error = "unsupported capture format: " + classicError;
    return false;
}

}  // namespace logi::flow::lib
