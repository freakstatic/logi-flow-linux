// SPDX-License-Identifier: GPL-2.0-or-later

#include "core/Result.hpp"
#include "core/SecureBytes.hpp"
#include "logi/flow/lib/protocol/MarconiCrypto.hpp"

#include "TestSupport.hpp"

#include <algorithm>
#include <memory>
#include <ranges>
#include <string>

namespace {

using logi::core::Error;
using logi::core::ErrorCode;
using logi::core::Result;
using logi::core::SecureBytes;
using namespace logi::flow::lib;
using logi::test::require;

void testAesGcmRoundTripAndTamperRejection() {
    std::string error;
    const Bytes keyId = randomBytes(32, &error);
    const Bytes key = randomBytes(32, &error);
    require(keyId.size() == 32 && key.size() == 32, "random key/keyId generation failed");

    const Bytes plaintext = "hello marconi authenticated payload";
    const Bytes wire = buildMarconiFrame(keyId, key, plaintext, &error);
    require(!wire.empty(), "buildMarconiFrame failed: " + error);

    Frame frame;
    require(parseMarconiFrame(wire, &frame, &error), "parseMarconiFrame failed: " + error);
    require(frame.keyId == keyId, "parsed keyId mismatch");
    require(frame.nonce.size() == kAesGcmNonceBytes && frame.tag.size() == kAesGcmTagBytes,
            "unexpected AES-GCM nonce/tag length");

    Bytes decrypted;
    require(decryptAesGcm(frame, key, &decrypted, &error) && decrypted == plaintext,
            "AES-GCM decrypt round trip failed");

    // Flip a bit in the authentication tag -> must reject.
    Frame badTag = frame;
    badTag.tag[0] ^= 0x01;
    require(!decryptAesGcm(badTag, key, &decrypted, &error), "tampered tag was accepted");

    // Flip a bit in ciphertext -> must reject.
    Frame badCiphertext = frame;
    badCiphertext.ciphertext[0] ^= 0x80;
    require(!decryptAesGcm(badCiphertext, key, &decrypted, &error), "tampered ciphertext was accepted");

    // Flip a bit in nonce -> must reject.
    Frame badNonce = frame;
    badNonce.nonce[0] ^= 0x04;
    require(!decryptAesGcm(badNonce, key, &decrypted, &error), "tampered nonce was accepted");

    // Wrong key -> must reject.
    Bytes wrongKey = key;
    wrongKey[31] ^= 0xff;
    require(!decryptAesGcm(frame, wrongKey, &decrypted, &error), "wrong AES key was accepted");

    // Truncated wire frames -> parse must fail safely.
    for (const std::size_t cut : {std::size_t{0}, std::size_t{16}, std::size_t{35}, wire.size() - 1}) {
        Frame truncated;
        require(!parseMarconiFrame(wire.substr(0, cut), &truncated, &error), "truncated frame parsed");
    }

    // Invalid key/plaintext inputs to builder -> must reject cleanly.
    require(buildMarconiFrame(Bytes(16, 'a'), key, plaintext, &error).empty(), "short keyId accepted");
    require(buildMarconiFrame(keyId, Bytes(16, 'b'), plaintext, &error).empty(), "short key accepted");
    require(buildMarconiFrame(keyId, key, {}, &error).empty(), "empty plaintext accepted");
}

void testX25519AndKdf() {
    std::string error;
    const auto alice = generateX25519KeyPair(&error);
    const auto bob = generateX25519KeyPair(&error);
    require(alice.privateKey.size() == 32 && alice.publicKey.size() == 32, "alice keygen failed");
    require(bob.privateKey.size() == 32 && bob.publicKey.size() == 32, "bob keygen failed");

    const Bytes secretA = deriveX25519SharedSecret(alice.privateKey, bob.publicKey, &error);
    const Bytes secretB = deriveX25519SharedSecret(bob.privateKey, alice.publicKey, &error);
    require(secretA.size() == 32 && secretA == secretB, "X25519 shared secret not symmetric");

    // Invalid key lengths must fail.
    require(deriveX25519SharedSecret(Bytes(31, '\1'), bob.publicKey, &error).empty(), "short private key accepted");
    require(deriveX25519SharedSecret(alice.privateKey, Bytes(33, '\1'), &error).empty(), "long public key accepted");

    // All-zero low-order public point must be rejected.
    require(deriveX25519SharedSecret(alice.privateKey, Bytes(32, '\0'), &error).empty(),
            "all-zero low-order X25519 point was accepted");

    // KDF determinism + null/empty/unknown digest rejection.
    const Bytes salt = "flow-kdf-salt";
    const Bytes key1 = deriveFromSecretAndSalt(secretA, salt, 32, 1, "SHA512", &error);
    const Bytes key2 = deriveFromSecretAndSalt(secretB, salt, 32, 1, "SHA512", &error);
    require(key1.size() == 32 && key1 == key2, "KDF output not deterministic");
    require(deriveFromSecretAndSalt(secretA, salt, 32, 1, nullptr, &error).empty(), "null digest accepted");
    require(deriveFromSecretAndSalt(secretA, salt, 32, 1, "", &error).empty(), "empty digest accepted");
    require(deriveFromSecretAndSalt(secretA, salt, 32, 1, "NO_SUCH_DIGEST", &error).empty(), "unknown digest accepted");
}

void testSecureBytesHygiene() {
    // Small (SSO) buffer move + cleanse + constant-time compare.
    std::string raw = "short-secret";
    SecureBytes sso(std::move(raw));
    require(sso == "short-secret" && sso != "short-secrex", "SecureBytes equality mismatch");
    require(sso.span().size() == 12, "SecureBytes span size mismatch");

    SecureBytes moved(std::move(sso));
    require(sso.empty() && moved == "short-secret", "SecureBytes move failed");

    // Growing resize/reserve preserves content and shrinking cleanses cleanly.
    moved.reserve(128);
    require(moved == "short-secret", "SecureBytes reserve corrupted bytes");
    moved.resize(64);
    require(moved.size() == 64 && moved.view().starts_with("short-secret"), "SecureBytes grow resize failed");
    moved.resize(5);
    require(moved == "short", "SecureBytes shrink resize failed");
    moved.clear();
    require(moved.empty(), "SecureBytes clear failed");
}

void testResultMoveOnlyErgonomics() {
    Result<std::unique_ptr<int>> ok(std::make_unique<int>(42));
    require(ok.hasValue() && *ok.value() == 42, "move-only Result value failed");
    auto mapped = std::move(ok).transform([](std::unique_ptr<int> ptr) { return *ptr + 1; });
    require(mapped.hasValue() && mapped.value() == 43, "rvalue transform failed");

    Result<std::unique_ptr<int>> failed(Error(ErrorCode::Crypto, "bad"));
    auto fallback = std::move(failed).valueOr(std::make_unique<int>(7));
    require(fallback && *fallback == 7, "rvalue valueOr fallback failed");

    Result<int> err(Error(ErrorCode::Timeout, "timed out"));
    auto movedErr = std::move(err).error();
    require(movedErr.code() == ErrorCode::Timeout && movedErr.message() == "timed out", "rvalue error() failed");
}

void testHexHelpers() {
    const Bytes raw("\x00\x0f\xab\xff", 4);
    const std::string hex = bytesToHex(raw);
    require(hex == "000fabff", "bytesToHex mismatch");
    bool ok = false;
    std::string error;
    const Bytes decoded = hexToBytes("0x00:0F_ab-ff", &ok, &error);
    require(ok && decoded == raw, "hexToBytes round trip failed");
    require(hexToBytes("abc", &ok, &error).empty() && !ok, "odd-length hex accepted");
    require(hexToBytes("zz", &ok, &error).empty() && !ok, "non-hex chars accepted");
}

}  // namespace

int main() {
    return logi::test::runTestSuite("MarconiCryptoTest", [] {
        testAesGcmRoundTripAndTamperRejection();
        testX25519AndKdf();
        testSecureBytesHygiene();
        testResultMoveOnlyErgonomics();
        testHexHelpers();
    });
}
