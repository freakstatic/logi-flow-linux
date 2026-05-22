#include "logi/flow/lib/MarconiCrypto.hpp"

#include <openssl/evp.h>
#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <fstream>
#include <iterator>
#include <memory>
#include <span>
#include <sstream>
#include <string_view>

namespace logi::flow::lib {
namespace {

using ByteSpan = std::span<const unsigned char>;

ByteSpan asBytes(std::string_view data) {
    return {reinterpret_cast<const unsigned char*>(data.data()), data.size()};
}

unsigned char byteAt(std::string_view data, std::size_t offset) {
    return static_cast<unsigned char>(data[offset]);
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

    std::optional<int> ipOffset;
    if (packet.size() >= 34 && be16(packet, 12) == 0x0800) {
        ipOffset = 14;
    } else if (packet.size() >= 20) {
        // PktMon pcapng exports can wrap the original Ethernet/IP frame inside
        // a synthetic Ethernet frame with an unknown ethertype. Scan the early
        // bytes for a plausible IPv4 header instead of requiring ethertype
        // 0x0800 at byte 12.
        const int scanLimit = std::min<int>(static_cast<int>(packet.size()) - 20, 96);
        for (int offset = 0; offset <= scanLimit; ++offset) {
            const auto versionIhl = byteAt(packet, offset);
            if ((versionIhl >> 4) != 4)
                continue;
            const int ihl = (versionIhl & 0x0f) * 4;
            if (ihl < 20 || packet.size() < static_cast<std::size_t>(offset + ihl))
                continue;
            const int totalLength = be16(packet, offset + 2);
            if (totalLength < ihl || packet.size() < static_cast<std::size_t>(offset + totalLength))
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

    const int ihl = (versionIhl & 0x0f) * 4;
    if (ihl < 20 || packet.size() < static_cast<std::size_t>(ipOffset.value() + ihl))
        return false;

    const int totalLength = be16(packet, ipOffset.value() + 2);
    if (totalLength < ihl || packet.size() < static_cast<std::size_t>(ipOffset.value() + totalLength))
        return false;

    const auto protocol = byteAt(packet, ipOffset.value() + 9);
    const int bodyOffset = ipOffset.value() + ihl;
    const int bodyLength = totalLength - ihl;

    if (protocol == 17) {  // UDP
        if (bodyLength < 8)
            return false;
        const auto src = be16(packet, bodyOffset);
        const auto dst = be16(packet, bodyOffset + 2);
        const auto udpLength = be16(packet, bodyOffset + 4);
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
        const int tcpHeaderLength = ((byteAt(packet, bodyOffset + 12) >> 4) & 0x0f) * 4;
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

using EvpMdCtxPtr = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;
using EvpCipherCtxPtr = std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)>;
using EvpPkeyCtxPtr = std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)>;
using EvpPkeyPtr = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;

void setError(std::string* error, std::string_view message) {
    if (error)
        *error = message;
}

}  // namespace

Bytes hexToBytes(std::string hex, bool* ok, std::string* error) {
    std::erase_if(hex, [](unsigned char ch) { return std::isspace(ch) || ch == ':' || ch == '_' || ch == '-'; });
    if (hex.size() >= 2 && hex[0] == '0' && (hex[1] == 'x' || hex[1] == 'X'))
        hex.erase(0, 2);

    if (hex.size() % 2 != 0) {
        if (ok)
            *ok = false;
        setError(error, "hex string has odd length");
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
        setError(error, "secret, key length, and count must be non-zero");
        return {};
    }

    const EVP_MD* md = EVP_get_digestbyname(digestName);
    if (!md) {
        if (error)
            *error = std::string("unknown digest: ") + digestName;
        return {};
    }

    Bytes key;
    Bytes previous;
    const int digestSize = EVP_MD_size(md);
    if (digestSize <= 0) {
        setError(error, "invalid digest size");
        return {};
    }

    while (static_cast<int>(key.size()) < keyLength) {
        Bytes digest(static_cast<std::size_t>(digestSize), '\0');
        unsigned int outLen = 0;
        EvpMdCtxPtr ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
        if (!ctx || EVP_DigestInit_ex(ctx.get(), md, nullptr) != 1) {
            setError(error, "EVP_DigestInit_ex failed");
            return {};
        }
        if (!previous.empty() && EVP_DigestUpdate(ctx.get(), previous.data(), previous.size()) != 1) {
            setError(error, "EVP_DigestUpdate(previous) failed");
            return {};
        }
        if (EVP_DigestUpdate(ctx.get(), secret.data(), secret.size()) != 1) {
            setError(error, "EVP_DigestUpdate(secret) failed");
            return {};
        }
        if (!salt.empty() && EVP_DigestUpdate(ctx.get(), salt.data(), salt.size()) != 1) {
            setError(error, "EVP_DigestUpdate(salt) failed");
            return {};
        }
        if (EVP_DigestFinal_ex(ctx.get(), reinterpret_cast<unsigned char*>(digest.data()), &outLen) != 1) {
            setError(error, "EVP_DigestFinal_ex failed");
            return {};
        }
        digest.resize(outLen);

        for (int i = 1; i < count; ++i) {
            Bytes iterDigest(static_cast<std::size_t>(digestSize), '\0');
            unsigned int iterLen = 0;
            EvpMdCtxPtr iterCtx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
            if (!iterCtx || EVP_DigestInit_ex(iterCtx.get(), md, nullptr) != 1 ||
                EVP_DigestUpdate(iterCtx.get(), digest.data(), digest.size()) != 1 ||
                EVP_DigestFinal_ex(iterCtx.get(), reinterpret_cast<unsigned char*>(iterDigest.data()), &iterLen) != 1) {
                setError(error, "digest count iteration failed");
                return {};
            }
            iterDigest.resize(iterLen);
            digest = std::move(iterDigest);
        }

        previous = digest;
        key.append(digest.substr(0, static_cast<std::size_t>(keyLength) - key.size()));
    }

    return key;
}

bool parseMarconiFrame(const Bytes& payload, Frame* frame, std::string* error) {
    if (!frame)
        return false;
    if (payload.size() < 60) {
        setError(error, "payload too short for Marconi frame");
        return false;
    }

    Frame parsed;
    parsed.keyId = payload.substr(0, 32);
    parsed.frameLength = be32(payload, 32);
    parsed.ivLength = be16(payload, 36);
    parsed.ciphertextLength = be32(payload, 38);
    parsed.macLength = be16(payload, 42);

    if (parsed.frameLength != payload.size() - 36 ||
        8u + parsed.ivLength + parsed.ciphertextLength + parsed.macLength != parsed.frameLength ||
        payload.size() != 44u + parsed.ivLength + parsed.ciphertextLength + parsed.macLength) {
        setError(error, "invalid frame lengths");
        return false;
    }

    constexpr std::size_t nonceOffset = 44;
    const std::size_t ciphertextOffset = nonceOffset + parsed.ivLength;
    const std::size_t tagOffset = ciphertextOffset + parsed.ciphertextLength;
    parsed.nonce = payload.substr(nonceOffset, parsed.ivLength);
    parsed.ciphertext = payload.substr(ciphertextOffset, parsed.ciphertextLength);
    parsed.tag = payload.substr(tagOffset, parsed.macLength);

    *frame = std::move(parsed);
    return true;
}

bool decryptAesGcm(const Frame& frame, const Bytes& key, Bytes* plaintext, std::string* error) {
    if (!plaintext)
        return false;
    if (key.size() != 32) {
        setError(error, "AES-256-GCM key must be 32 bytes");
        return false;
    }

    EvpCipherCtxPtr ctx(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
    if (!ctx) {
        setError(error, "EVP_CIPHER_CTX_new failed");
        return false;
    }

    Bytes out(frame.ciphertext.size(), '\0');
    int outLen = 0;
    int finalLen = 0;

    if (EVP_DecryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1 ||
        EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(frame.nonce.size()), nullptr) != 1 ||
        EVP_DecryptInit_ex(ctx.get(), nullptr, nullptr, reinterpret_cast<const unsigned char*>(key.data()),
                           reinterpret_cast<const unsigned char*>(frame.nonce.data())) != 1 ||
        EVP_DecryptUpdate(ctx.get(), reinterpret_cast<unsigned char*>(out.data()), &outLen,
                          reinterpret_cast<const unsigned char*>(frame.ciphertext.data()),
                          static_cast<int>(frame.ciphertext.size())) != 1 ||
        EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_TAG, static_cast<int>(frame.tag.size()),
                            const_cast<char*>(frame.tag.data())) != 1 ||
        EVP_DecryptFinal_ex(ctx.get(), reinterpret_cast<unsigned char*>(out.data()) + outLen, &finalLen) != 1) {
        setError(error, "AES-GCM decrypt/authentication failed");
        return false;
    }

    out.resize(static_cast<std::size_t>(outLen + finalLen));
    *plaintext = std::move(out);
    return true;
}

std::optional<int> plaintextPacketOffset(const Bytes& plaintext) noexcept {
    if (plaintext.size() < 2)
        return std::nullopt;
    const int randomLength = byteAt(plaintext, 0);
    const int flags = byteAt(plaintext, 1);
    int offset = 2 + randomLength;
    if (flags & 1)
        offset += 24;
    if (offset > static_cast<int>(plaintext.size()))
        return std::nullopt;
    return offset;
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

Bytes buildMarconiFrame(const Bytes& keyId, const Bytes& key, const Bytes& plaintext, const Bytes& nonce,
                        std::string* error) {
    if (keyId.size() != 32 || key.size() != 32 || nonce.empty()) {
        setError(error, "keyId/key/nonce lengths are invalid");
        return {};
    }

    EvpCipherCtxPtr ctx(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
    if (!ctx) {
        setError(error, "EVP_CIPHER_CTX_new failed");
        return {};
    }

    Bytes ciphertext(plaintext.size(), '\0');
    Bytes tag(16, '\0');
    int outLen = 0;
    int finalLen = 0;

    if (EVP_EncryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1 ||
        EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(nonce.size()), nullptr) != 1 ||
        EVP_EncryptInit_ex(ctx.get(), nullptr, nullptr, reinterpret_cast<const unsigned char*>(key.data()),
                           reinterpret_cast<const unsigned char*>(nonce.data())) != 1 ||
        EVP_EncryptUpdate(ctx.get(), reinterpret_cast<unsigned char*>(ciphertext.data()), &outLen,
                          reinterpret_cast<const unsigned char*>(plaintext.data()),
                          static_cast<int>(plaintext.size())) != 1 ||
        EVP_EncryptFinal_ex(ctx.get(), reinterpret_cast<unsigned char*>(ciphertext.data()) + outLen, &finalLen) != 1 ||
        EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_GET_TAG, static_cast<int>(tag.size()), tag.data()) != 1) {
        setError(error, "AES-GCM encrypt failed");
        return {};
    }

    ciphertext.resize(static_cast<std::size_t>(outLen + finalLen));

    Bytes frame;
    frame.reserve(44 + nonce.size() + ciphertext.size() + tag.size());
    frame.append(keyId);
    const auto frameLen = static_cast<std::uint32_t>(8 + nonce.size() + ciphertext.size() + tag.size());
    appendBe32(&frame, frameLen);
    appendBe16(&frame, static_cast<std::uint16_t>(nonce.size()));
    appendBe32(&frame, static_cast<std::uint32_t>(ciphertext.size()));
    appendBe16(&frame, static_cast<std::uint16_t>(tag.size()));
    frame.append(nonce);
    frame.append(ciphertext);
    frame.append(tag);
    return frame;
}

X25519KeyPair generateX25519KeyPair(std::string* error) {
    X25519KeyPair pair;
    EvpPkeyCtxPtr ctx(EVP_PKEY_CTX_new_id(EVP_PKEY_X25519, nullptr), EVP_PKEY_CTX_free);
    if (!ctx || EVP_PKEY_keygen_init(ctx.get()) != 1) {
        setError(error, "X25519 keygen init failed");
        return pair;
    }

    EVP_PKEY* raw = nullptr;
    if (EVP_PKEY_keygen(ctx.get(), &raw) != 1 || !raw) {
        setError(error, "X25519 keygen failed");
        return pair;
    }
    EvpPkeyPtr key(raw, EVP_PKEY_free);

    std::size_t privLen = 32;
    std::size_t pubLen = 32;
    pair.privateKey.resize(32);
    pair.publicKey.resize(32);
    if (EVP_PKEY_get_raw_private_key(key.get(), reinterpret_cast<unsigned char*>(pair.privateKey.data()), &privLen) !=
            1 ||
        EVP_PKEY_get_raw_public_key(key.get(), reinterpret_cast<unsigned char*>(pair.publicKey.data()), &pubLen) != 1 ||
        privLen != 32 || pubLen != 32) {
        setError(error, "failed to export X25519 keypair");
        pair.privateKey.clear();
        pair.publicKey.clear();
    }
    return pair;
}

Bytes deriveX25519SharedSecret(const Bytes& privateKey, const Bytes& peerPublicKey, std::string* error) {
    if (privateKey.size() != 32 || peerPublicKey.size() != 32) {
        setError(error, "X25519 private/public keys must be 32 bytes");
        return {};
    }

    EvpPkeyPtr priv(
        EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr,
                                     reinterpret_cast<const unsigned char*>(privateKey.data()), privateKey.size()),
        EVP_PKEY_free);
    EvpPkeyPtr peer(
        EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, nullptr,
                                    reinterpret_cast<const unsigned char*>(peerPublicKey.data()), peerPublicKey.size()),
        EVP_PKEY_free);
    if (!priv || !peer) {
        setError(error, "failed to create X25519 EVP keys");
        return {};
    }

    EvpPkeyCtxPtr ctx(EVP_PKEY_CTX_new(priv.get(), nullptr), EVP_PKEY_CTX_free);
    if (!ctx || EVP_PKEY_derive_init(ctx.get()) != 1 || EVP_PKEY_derive_set_peer(ctx.get(), peer.get()) != 1) {
        setError(error, "X25519 derive init failed");
        return {};
    }

    std::size_t secretLen = 0;
    if (EVP_PKEY_derive(ctx.get(), nullptr, &secretLen) != 1 || secretLen == 0) {
        setError(error, "X25519 derive length failed");
        return {};
    }
    Bytes secret(secretLen, '\0');
    if (EVP_PKEY_derive(ctx.get(), reinterpret_cast<unsigned char*>(secret.data()), &secretLen) != 1) {
        setError(error, "X25519 derive failed");
        return {};
    }
    secret.resize(secretLen);
    return secret;
}

Bytes randomBytes(int length, std::string* error) {
    if (length <= 0) {
        setError(error, "random length must be positive");
        return {};
    }
    Bytes out(static_cast<std::size_t>(length), '\0');
    if (RAND_bytes(reinterpret_cast<unsigned char*>(out.data()), length) != 1) {
        setError(error, "RAND_bytes failed");
        return {};
    }
    return out;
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
        setError(error, "pcap too short");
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
