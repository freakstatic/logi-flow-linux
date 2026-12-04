#include "logi/flow/lib/protocol/MarconiCrypto.hpp"

#include "logi/flow/lib/protocol/FlowProtocolInternal.hpp"
#include "logi/flow/lib/protocol/WireReader.hpp"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstring>
#include <limits>
#include <memory>
#include <string_view>

namespace logi::flow::lib {
namespace {

using EvpMdCtxPtr = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;
using EvpCipherCtxPtr = std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)>;
using EvpPkeyPtr = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
using EvpPkeyCtxPtr = std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)>;

const EVP_MD* resolveDigest(const char* digestName, std::string* error) {
    if (!digestName || digestName[0] == '\0') {
        setFlowProtocolError(error, "digest name is empty");
        return nullptr;
    }
    const EVP_MD* md = EVP_get_digestbyname(digestName);
    if (!md) {
        if (error)
            *error = std::string("unknown digest: ") + digestName;
    }
    return md;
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
    for (const char ch : data) {
        const auto byte = static_cast<unsigned char>(ch);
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

    EvpMdCtxPtr ctx(EVP_MD_CTX_new(), &EVP_MD_CTX_free);
    if (!ctx) {
        setFlowProtocolError(error, "failed to allocate EVP_MD_CTX");
        return {};
    }

    // Matches thekogans::crypto::SymmetricKey::FromSecretAndSalt:
    // D_i = H^count(D_{i-1} || secret || salt), concatenated to keyLength bytes.
    const auto targetLength = static_cast<std::size_t>(keyLength);
    Bytes key;
    key.reserve(targetLength);
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int digestLength = 0;

    while (key.size() < targetLength) {
        if (EVP_DigestInit_ex(ctx.get(), md, nullptr) != 1 ||
            (digestLength > 0 && EVP_DigestUpdate(ctx.get(), digest.data(), digestLength) != 1) ||
            EVP_DigestUpdate(ctx.get(), secret.data(), secret.size()) != 1 ||
            (!salt.empty() && EVP_DigestUpdate(ctx.get(), salt.data(), salt.size()) != 1) ||
            EVP_DigestFinal_ex(ctx.get(), digest.data(), &digestLength) != 1) {
            OPENSSL_cleanse(digest.data(), digest.size());
            if (!key.empty())
                OPENSSL_cleanse(key.data(), key.size());
            setFlowProtocolError(error, "FromSecretAndSalt digest failed");
            return {};
        }
        for (int i = 1; i < count; ++i) {
            if (EVP_DigestInit_ex(ctx.get(), md, nullptr) != 1 ||
                EVP_DigestUpdate(ctx.get(), digest.data(), digestLength) != 1 ||
                EVP_DigestFinal_ex(ctx.get(), digest.data(), &digestLength) != 1) {
                OPENSSL_cleanse(digest.data(), digest.size());
                if (!key.empty())
                    OPENSSL_cleanse(key.data(), key.size());
                setFlowProtocolError(error, "FromSecretAndSalt iteration failed");
                return {};
            }
        }
        const std::size_t take = std::min(targetLength - key.size(), static_cast<std::size_t>(digestLength));
        key.append(reinterpret_cast<const char*>(digest.data()), take);
    }

    OPENSSL_cleanse(digest.data(), digest.size());
    return key;
}

bool parseMarconiFrame(const Bytes& payload, Frame* frame, std::string* error) {
    if (!frame)
        return false;
    if (payload.size() < kFrameHeaderSize + kCiphertextHeaderSize + 1) {
        setFlowProtocolError(error, "payload too short for Marconi frame");
        return false;
    }

    WireCursor cursor(payload);
    const std::string_view keyId = cursor.take(kMarconiKeyIdSize, "invalid Marconi frame");
    const auto frameLength = static_cast<std::uint32_t>(cursor.be(4, "invalid Marconi frame"));
    const auto ivLength = static_cast<std::uint16_t>(cursor.be(2, "invalid Marconi frame"));
    const auto ciphertextLength = static_cast<std::uint32_t>(cursor.be(4, "invalid Marconi frame"));
    const auto macLength = static_cast<std::uint16_t>(cursor.be(2, "invalid Marconi frame"));
    if (!cursor.ok()) {
        setFlowProtocolError(error, "invalid Marconi frame");
        return false;
    }

    const std::size_t framePayloadLength = payload.size() - kFrameHeaderSize;
    if (framePayloadLength != frameLength || framePayloadLength < kCiphertextHeaderSize) {
        setFlowProtocolError(error, "invalid frame lengths");
        return false;
    }

    const std::size_t contentLength = framePayloadLength - kCiphertextHeaderSize;
    if (ivLength != kAesGcmNonceBytes || macLength != kAesGcmTagBytes || ciphertextLength == 0 ||
        ivLength > contentLength || macLength > contentLength - ivLength ||
        ciphertextLength != contentLength - ivLength - macLength) {
        setFlowProtocolError(error, "invalid frame lengths or AES-GCM parameters");
        return false;
    }

    const std::string_view nonce = cursor.take(ivLength, "invalid Marconi frame");
    const std::string_view ciphertext = cursor.take(ciphertextLength, "invalid Marconi frame");
    const std::string_view tag = cursor.take(macLength, "invalid Marconi frame");
    if (!cursor.ok()) {
        setFlowProtocolError(error, "invalid Marconi frame");
        return false;
    }

    Frame parsed;
    parsed.keyId.assign(keyId.data(), keyId.size());
    parsed.frameLength = frameLength;
    parsed.ivLength = ivLength;
    parsed.ciphertextLength = ciphertextLength;
    parsed.macLength = macLength;
    parsed.nonce.assign(nonce.data(), nonce.size());
    parsed.ciphertext.assign(ciphertext.data(), ciphertext.size());
    parsed.tag.assign(tag.data(), tag.size());

    *frame = std::move(parsed);
    return true;
}

bool decryptAesGcm(const Frame& frame, const Bytes& key, Bytes* plaintext, std::string* error) {
    if (!plaintext)
        return false;
    if (key.size() != 32) {
        setFlowProtocolError(error, "AES-256-GCM key must be 32 bytes");
        return false;
    }
    if (frame.ivLength != kAesGcmNonceBytes || frame.macLength != kAesGcmTagBytes ||
        frame.nonce.size() != frame.ivLength || frame.ciphertext.empty() ||
        frame.ciphertext.size() != frame.ciphertextLength || frame.tag.size() != frame.macLength ||
        frame.ciphertext.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        setFlowProtocolError(error, "invalid frame lengths or AES-GCM parameters");
        return false;
    }

    EvpCipherCtxPtr ctx(EVP_CIPHER_CTX_new(), &EVP_CIPHER_CTX_free);
    if (!ctx) {
        setFlowProtocolError(error, "failed to allocate EVP_CIPHER_CTX");
        return false;
    }

    Bytes out(frame.ciphertext.size(), '\0');
    int outLen = 0;
    int finalLen = 0;
    std::array<unsigned char, kAesGcmTagBytes> tagCopy{};
    std::memcpy(tagCopy.data(), frame.tag.data(), tagCopy.size());

    if (EVP_DecryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1 ||
        EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(frame.nonce.size()), nullptr) != 1 ||
        EVP_DecryptInit_ex(ctx.get(), nullptr, nullptr, reinterpret_cast<const unsigned char*>(key.data()),
                           reinterpret_cast<const unsigned char*>(frame.nonce.data())) != 1 ||
        EVP_DecryptUpdate(ctx.get(), reinterpret_cast<unsigned char*>(out.data()), &outLen,
                          reinterpret_cast<const unsigned char*>(frame.ciphertext.data()),
                          static_cast<int>(frame.ciphertext.size())) != 1 ||
        EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_TAG, static_cast<int>(tagCopy.size()), tagCopy.data()) != 1 ||
        EVP_DecryptFinal_ex(ctx.get(), reinterpret_cast<unsigned char*>(out.data()) + outLen, &finalLen) != 1) {
        OPENSSL_cleanse(out.data(), out.size());
        setFlowProtocolError(error, "AES-GCM decrypt/authentication failed");
        return false;
    }

    out.resize(static_cast<std::size_t>(outLen + finalLen));
    *plaintext = std::move(out);
    return true;
}

std::optional<int> plaintextPacketOffset(const Bytes& plaintext) noexcept {
    if (plaintext.size() < kPlaintextHeaderSize)
        return std::nullopt;
    const auto randomLength = static_cast<std::uint8_t>(static_cast<unsigned char>(plaintext[0]));
    const auto flags = static_cast<std::uint8_t>(static_cast<unsigned char>(plaintext[1]));
    std::size_t offset = kPlaintextHeaderSize + static_cast<std::size_t>(randomLength);
    if ((flags & kPlaintextFlagSessionHeader) != 0)
        offset += kSessionHeaderSize;
    if (offset > plaintext.size() || offset > static_cast<std::size_t>(std::numeric_limits<int>::max()))
        return std::nullopt;
    return static_cast<int>(offset);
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
    if (keyId.size() != kMarconiKeyIdSize || key.size() != 32) {
        setFlowProtocolError(error, "keyId/key lengths are invalid");
        return {};
    }
    if (plaintext.empty() ||
        plaintext.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()) - kAesGcmTagBytes) {
        setFlowProtocolError(error, "plaintext must be non-empty");
        return {};
    }

    std::array<unsigned char, kAesGcmNonceBytes> nonce{};
    if (RAND_bytes(nonce.data(), static_cast<int>(nonce.size())) != 1) {
        setFlowProtocolError(error, "AES-GCM nonce generation failed");
        return {};
    }

    EvpCipherCtxPtr ctx(EVP_CIPHER_CTX_new(), &EVP_CIPHER_CTX_free);
    if (!ctx) {
        setFlowProtocolError(error, "failed to allocate EVP_CIPHER_CTX");
        return {};
    }

    Bytes ciphertext(plaintext.size(), '\0');
    std::array<unsigned char, kAesGcmTagBytes> tag{};
    int outLen = 0;
    int finalLen = 0;

    if (EVP_EncryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1 ||
        EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(nonce.size()), nullptr) != 1 ||
        EVP_EncryptInit_ex(ctx.get(), nullptr, nullptr, reinterpret_cast<const unsigned char*>(key.data()),
                           nonce.data()) != 1 ||
        EVP_EncryptUpdate(ctx.get(), reinterpret_cast<unsigned char*>(ciphertext.data()), &outLen,
                          reinterpret_cast<const unsigned char*>(plaintext.data()),
                          static_cast<int>(plaintext.size())) != 1 ||
        EVP_EncryptFinal_ex(ctx.get(), reinterpret_cast<unsigned char*>(ciphertext.data()) + outLen, &finalLen) != 1 ||
        EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_GET_TAG, static_cast<int>(tag.size()), tag.data()) != 1) {
        setFlowProtocolError(error, "AES-GCM encrypt failed");
        return {};
    }

    ciphertext.resize(static_cast<std::size_t>(outLen + finalLen));
    const auto framePayloadLength =
        static_cast<std::uint32_t>(kCiphertextHeaderSize + nonce.size() + ciphertext.size() + tag.size());

    WireWriter writer(kFrameHeaderSize + framePayloadLength);
    writer.raw(keyId);
    writer.be32(framePayloadLength);
    writer.be16(static_cast<std::uint16_t>(nonce.size()));
    writer.be32(static_cast<std::uint32_t>(ciphertext.size()));
    writer.be16(static_cast<std::uint16_t>(tag.size()));
    writer.raw(nonce);
    writer.raw(ciphertext);
    writer.raw(tag);
    return std::move(writer).take();
}

X25519KeyPair generateX25519KeyPair(std::string* error) {
    X25519KeyPair pair;
    EvpPkeyCtxPtr ctx(EVP_PKEY_CTX_new_id(EVP_PKEY_X25519, nullptr), &EVP_PKEY_CTX_free);
    EVP_PKEY* rawKey = nullptr;
    if (!ctx || EVP_PKEY_keygen_init(ctx.get()) != 1 || EVP_PKEY_keygen(ctx.get(), &rawKey) != 1) {
        setFlowProtocolError(error, "failed to generate X25519 keypair");
        return pair;
    }
    EvpPkeyPtr key(rawKey, &EVP_PKEY_free);

    std::size_t privLen = kX25519KeySize;
    std::size_t pubLen = kX25519KeySize;
    pair.privateKey.resize(kX25519KeySize);
    pair.publicKey.resize(kX25519KeySize);
    if (EVP_PKEY_get_raw_private_key(key.get(), reinterpret_cast<unsigned char*>(pair.privateKey.data()), &privLen) !=
            1 ||
        EVP_PKEY_get_raw_public_key(key.get(), reinterpret_cast<unsigned char*>(pair.publicKey.data()), &pubLen) != 1 ||
        privLen != kX25519KeySize || pubLen != kX25519KeySize) {
        OPENSSL_cleanse(pair.privateKey.data(), pair.privateKey.size());
        pair.privateKey.clear();
        pair.publicKey.clear();
        setFlowProtocolError(error, "failed to export X25519 keypair");
    }
    return pair;
}

Bytes deriveX25519SharedSecret(const Bytes& privateKey, const Bytes& peerPublicKey, std::string* error) {
    if (privateKey.size() != kX25519KeySize || peerPublicKey.size() != kX25519KeySize) {
        setFlowProtocolError(error, "X25519 private/public keys must be 32 bytes");
        return {};
    }

    EvpPkeyPtr privKey(
        EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr,
                                     reinterpret_cast<const unsigned char*>(privateKey.data()), privateKey.size()),
        &EVP_PKEY_free);
    EvpPkeyPtr pubKey(
        EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, nullptr,
                                    reinterpret_cast<const unsigned char*>(peerPublicKey.data()), peerPublicKey.size()),
        &EVP_PKEY_free);
    if (!privKey || !pubKey) {
        setFlowProtocolError(error, "X25519 key import failed");
        return {};
    }

    EvpPkeyCtxPtr ctx(EVP_PKEY_CTX_new(privKey.get(), nullptr), &EVP_PKEY_CTX_free);
    Bytes secret(kX25519KeySize, '\0');
    std::size_t secretLen = secret.size();
    if (!ctx || EVP_PKEY_derive_init(ctx.get()) != 1 || EVP_PKEY_derive_set_peer(ctx.get(), pubKey.get()) != 1 ||
        EVP_PKEY_derive(ctx.get(), reinterpret_cast<unsigned char*>(secret.data()), &secretLen) != 1 ||
        secretLen != kX25519KeySize) {
        OPENSSL_cleanse(secret.data(), secret.size());
        setFlowProtocolError(error, "X25519 derive failed");
        return {};
    }

    static constexpr std::array<unsigned char, kX25519KeySize> kZeroSecret{};
    if (CRYPTO_memcmp(secret.data(), kZeroSecret.data(), kZeroSecret.size()) == 0) {
        OPENSSL_cleanse(secret.data(), secret.size());
        setFlowProtocolError(error, "X25519 shared secret is all zeros (small-order public key)");
        return {};
    }
    return secret;
}

Bytes randomBytes(int length, std::string* error) {
    if (length <= 0) {
        setFlowProtocolError(error, "random length must be positive");
        return {};
    }
    Bytes out(static_cast<std::size_t>(length), '\0');
    if (RAND_bytes(reinterpret_cast<unsigned char*>(out.data()), length) != 1) {
        OPENSSL_cleanse(out.data(), out.size());
        setFlowProtocolError(error, "random byte generation failed");
        return {};
    }
    return out;
}

}  // namespace logi::flow::lib
