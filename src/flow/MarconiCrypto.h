#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace logi::flow {

using Bytes = std::string;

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

Bytes hexToBytes(std::string hex, bool *ok = nullptr, std::string *error = nullptr);
std::string bytesToHex(const Bytes &data);

Bytes deriveFromSecretAndSalt(
    const Bytes &secret,
    const Bytes &salt,
    int keyLength = 32,
    int count = 1,
    const char *digestName = "SHA512",
    std::string *error = nullptr);

bool parseMarconiFrame(const Bytes &payload, Frame *frame, std::string *error = nullptr);
bool decryptAesGcm(const Frame &frame, const Bytes &key, Bytes *plaintext, std::string *error = nullptr);

int plaintextPacketOffset(const Bytes &plaintext);
std::string packetClassName(const Bytes &plaintext);

Bytes buildMarconiFrame(
    const Bytes &keyId,
    const Bytes &key,
    const Bytes &plaintext,
    const Bytes &nonce,
    std::string *error = nullptr);

struct X25519KeyPair {
    Bytes privateKey;
    Bytes publicKey;
};

X25519KeyPair generateX25519KeyPair(std::string *error = nullptr);
Bytes deriveX25519SharedSecret(
    const Bytes &privateKey,
    const Bytes &peerPublicKey,
    std::string *error = nullptr);

Bytes randomBytes(int length, std::string *error = nullptr);

bool readPcapPackets(const std::string &path, std::vector<PcapPacket> *packets, std::string *error = nullptr);

} // namespace logi::flow
