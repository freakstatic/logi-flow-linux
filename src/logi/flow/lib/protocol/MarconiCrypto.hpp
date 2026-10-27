#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace logi::flow::lib {

using Bytes = std::string;
// AES-GCM standard nonce length (12 bytes / 96 bits) used by parsed
// Marconi frames produced by the current Logitech/thekogans stack.
inline constexpr std::uint16_t kAesGcmNonceBytes = 12;
// AES-GCM authentication tag length (16 bytes / 128 bits) used by Marconi.
inline constexpr std::uint16_t kAesGcmTagBytes = 16;

struct Frame {
    Bytes keyId;
    std::uint32_t frameLength = 0;
    std::uint16_t ivLength = 0;
    std::uint32_t ciphertextLength = 0;
    std::uint16_t macLength = 0;
    Bytes nonce;
    Bytes ciphertext;
    Bytes tag;
};

struct PcapPacket {
    int number = 0;
    Bytes payload;
    std::string protocol;
    std::string sourceAddress;
    std::string destinationAddress;
    std::uint16_t sourcePort = 0;
    std::uint16_t destinationPort = 0;
};

[[nodiscard]] Bytes hexToBytes(std::string hex, bool* ok = nullptr, std::string* error = nullptr);
[[nodiscard]] std::string bytesToHex(const Bytes& data);

[[nodiscard]] Bytes deriveFromSecretAndSalt(const Bytes& secret, const Bytes& salt, int keyLength = 32, int count = 1,
                                            const char* digestName = "SHA512", std::string* error = nullptr);

[[nodiscard]] bool parseMarconiFrame(const Bytes& payload, Frame* frame, std::string* error = nullptr);
[[nodiscard]] bool decryptAesGcm(const Frame& frame, const Bytes& key, Bytes* plaintext, std::string* error = nullptr);

[[nodiscard]] std::optional<int> plaintextPacketOffset(const Bytes& plaintext) noexcept;
[[nodiscard]] std::string packetClassName(const Bytes& plaintext);

[[nodiscard]] Bytes buildMarconiFrame(const Bytes& keyId, const Bytes& key, const Bytes& plaintext,
                                      std::string* error = nullptr);

struct X25519KeyPair {
    Bytes privateKey;
    Bytes publicKey;
};

[[nodiscard]] X25519KeyPair generateX25519KeyPair(std::string* error = nullptr);
[[nodiscard]] Bytes deriveX25519SharedSecret(const Bytes& privateKey, const Bytes& peerPublicKey,
                                             std::string* error = nullptr);

[[nodiscard]] Bytes randomBytes(int length, std::string* error = nullptr);

[[nodiscard]] bool readPcapPackets(const std::string& path, std::vector<PcapPacket>* packets,
                                   std::string* error = nullptr);

}  // namespace logi::flow::lib
