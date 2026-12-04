#include "logi/flow/lib/protocol/FlowProtocolInternal.hpp"

namespace logi::flow::lib {
namespace {

constexpr std::string_view kServerHelloBodyTemplateHex =
    "464152532353657276657248656c6c6f5061636b65740001da051d64696e6d3148383532373158424385ee0e885d1527"
    "9231ddbdb3ad83c4c83c6536d7f387216e09bbf03ab72155ee4145434448455f45434453415f4145532d3235362d4743"
    "4d5f534841322d35313246415253334448454b657945786368616e67653a3a444845506172616d73000112041a64cb09"
    "6ecbc8ffd1a3ea839f0ef1b21c7a906b07eb442cc59a94fe7738435001ffffffffffffffffffffffffffffffffffffff"
    "ffffffffffffffffffffffffff014641525319583235353139506172616d73000145f796a0d24d77fe8e2182a75be49b"
    "6b2fdd2a82d552c5325a027a585043cbf5e70101014111534841322d3531320394d5de8fe511ffc6a3424993ac749d65"
    "1eb1eaccc97f8b75e36286ce2ed4d403010146415253275832353531394173796d6d65747269634b6579000187340fd8"
    "c9079fe5c7f68ac3b82e225f35a7149e6ba83cc31cdb9e06a266cfd96e0101008410971be4731a174f2bb2ee8c62222c"
    "d10dcb0e4f362f09c795bdd4ec93e36b";
constexpr std::string_view kClientHelloBodyTemplateHex =
    "4641525323436c69656e7448656c6c6f5061636b657400015e051f4445534b544f502d364a4b43474e30414543444845"
    "5f45434453415f4145532d3235362d47434d5f534841322d35313246415253334448454b657945786368616e67653a3a"
    "444845506172616d7300011204565e743b81a41760b9ec2f78a4e7e626772b8c4bbe713c0c538034baee7a657e01ffff"
    "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff014641525319583235353139506172616d73"
    "00014516c63e22fabd366f6cffa955e8f854d7014bec2ae67e022831f08effc48e7ad50101014111534841322d353132"
    "03443b7b4e6cb7430e4f177001a030d69607e23065f8b504cc33f51eb2cb156dac010146415253275832353531394173"
    "796d6d65747269634b657900018701c8c877f0a744645fa5a05f7374a35af1b99444c37f28a91ff79461ac60ec1e0101"
    "005e1df8ec87e107a546250ab5b7d202d76d03f98ffbe903f9854a6f75f5bdca75";
constexpr std::string_view kPromoteConnectionBodyTemplateHex =
    "464152532f50726f6d6f7465436f6e6e656374696f6e5061636b65740001211f4445534b544f502d42485345415039";

struct X25519ObjectInfo {
    int start = 0;
    int payloadOffset = 0;
    int end = 0;
    int idOffset = 0;
    int keyOffset = 0;
    Bytes object;
    Bytes id;
    Bytes publicKey;
};

Bytes x25519ObjectMarker() {
    return Bytes("FARS'X25519AsymmetricKey");
}

std::optional<X25519ObjectInfo> parseFirstX25519Object(const Bytes& body, int fromOffset = 0) {
    if (fromOffset < 0 || body.size() > std::size_t{64} * 1024)
        return std::nullopt;
    const Bytes marker = x25519ObjectMarker();
    const auto markerIndex = body.find(marker, static_cast<std::size_t>(fromOffset));
    if (markerIndex == Bytes::npos)
        return std::nullopt;

    int cursor = static_cast<int>(markerIndex + marker.size());
    if (cursor + 3 > static_cast<int>(body.size()) || body.substr(cursor, 2) != Bytes("\0\1", 2))
        return std::nullopt;

    int objectSizeLength = 0;
    const auto objectSize = readEncodedSizeT(body, cursor + 2, &objectSizeLength);
    if (objectSizeLength <= 0)
        return std::nullopt;

    const int payloadOffset = cursor + 2 + objectSizeLength;
    if (static_cast<std::size_t>(payloadOffset) > body.size() ||
        objectSize > body.size() - static_cast<std::size_t>(payloadOffset))
        return std::nullopt;
    const int end = payloadOffset + static_cast<int>(objectSize);

    cursor = payloadOffset;
    if (cursor + static_cast<int>(kX25519KeySize) > end)
        return std::nullopt;
    const int idOffset = cursor;
    Bytes objectId = body.substr(cursor, kX25519KeySize);
    cursor += kX25519KeySize;

    int nameLengthSize = 0;
    const auto nameLength = readEncodedSizeT(body, cursor, &nameLengthSize);
    if (nameLengthSize <= 0 || cursor + nameLengthSize > end ||
        nameLength > static_cast<std::uint64_t>(end - cursor - nameLengthSize))
        return std::nullopt;
    cursor += nameLengthSize + static_cast<int>(nameLength);

    int descriptionLengthSize = 0;
    const auto descriptionLength = readEncodedSizeT(body, cursor, &descriptionLengthSize);
    if (descriptionLengthSize <= 0 || cursor + descriptionLengthSize > end ||
        descriptionLength > static_cast<std::uint64_t>(end - cursor - descriptionLengthSize))
        return std::nullopt;
    cursor += descriptionLengthSize + static_cast<int>(descriptionLength);

    if (cursor + 1 + static_cast<int>(kX25519KeySize) > end)
        return std::nullopt;
    ++cursor;
    const int keyOffset = cursor;
    Bytes publicKey = body.substr(cursor, kX25519KeySize);
    cursor += kX25519KeySize;
    if (cursor != end)
        return std::nullopt;

    return X25519ObjectInfo{
        .start = static_cast<int>(markerIndex),
        .payloadOffset = payloadOffset,
        .end = end,
        .idOffset = idOffset,
        .keyOffset = keyOffset,
        .object = body.substr(markerIndex, static_cast<std::size_t>(end - static_cast<int>(markerIndex))),
        .id = std::move(objectId),
        .publicKey = std::move(publicKey),
    };
}

Bytes firstSerializedX25519Object(const Bytes& body) {
    const auto info = parseFirstX25519Object(body);
    return info ? info->object : Bytes{};
}

bool patchFirstX25519Object(Bytes* body, const Bytes& objectId, const Bytes& publicKey, std::string* error) {
    if (!body || objectId.size() != kX25519KeySize || publicKey.size() != kX25519KeySize) {
        setFlowProtocolError(error, "X25519 object id/public key must be 32 bytes");
        return false;
    }

    const auto info = parseFirstX25519Object(*body);
    if (!info) {
        setFlowProtocolError(error, "X25519 object not found");
        return false;
    }

    body->replace(info->idOffset, kX25519KeySize, objectId);
    body->replace(info->keyOffset, kX25519KeySize, publicKey);
    return true;
}

}  // namespace

bool extractClientHandshakeMaterial(const Bytes& clientBody, Bytes* clientPublicKey, Bytes* sessionKeyId,
                                    Bytes* clientObject, std::string* error) {
    const auto info = parseFirstX25519Object(clientBody);
    if (!info) {
        setFlowProtocolError(error, "ClientHello X25519 object not found");
        return false;
    }
    if (info->start < 34) {
        setFlowProtocolError(error, "ClientHello session keyId offset invalid");
        return false;
    }

    if (clientPublicKey)
        *clientPublicKey = info->publicKey;
    if (sessionKeyId)
        *sessionKeyId = clientBody.substr(info->start - 34, kX25519KeySize);
    if (clientObject)
        *clientObject = info->object;
    return true;
}

namespace {

bool copyLiveDhePrefix(Bytes* serverBody, const Bytes& clientBody, std::string* error) {
    if (!serverBody) {
        setFlowProtocolError(error, "server body is null");
        return false;
    }

    const Bytes dheMarker = "FARS3DHEKeyExchange::DHEParams";
    const Bytes x25519Marker = x25519ObjectMarker();
    const auto serverDhe = serverBody->find(dheMarker);
    const auto serverX25519 = serverBody->find(x25519Marker, serverDhe);
    const auto clientDhe = clientBody.find(dheMarker);
    const auto clientX25519 = clientBody.find(x25519Marker, clientDhe);

    if (serverDhe == Bytes::npos || serverX25519 == Bytes::npos || clientDhe == Bytes::npos ||
        clientX25519 == Bytes::npos) {
        setFlowProtocolError(error, "DHE/X25519 markers missing");
        return false;
    }

    serverBody->replace(serverDhe, serverX25519 - serverDhe, clientBody.substr(clientDhe, clientX25519 - clientDhe));
    return true;
}

}  // namespace

PeerServerHandshakeMaterial makePeerServerHelloMaterial(const Bytes& clientBody, const std::string& localHostName,
                                                        std::string* error) {
    PeerServerHandshakeMaterial material;
    bool ok = false;
    Bytes body = hexToBytes(std::string(kServerHelloBodyTemplateHex), &ok, error);
    if (!ok)
        return material;

    Bytes clientPublic;
    Bytes sessionKeyId;
    Bytes clientObject;
    if (!extractClientHandshakeMaterial(clientBody, &clientPublic, &sessionKeyId, &clientObject, error))
        return material;

    auto keyPair = generateX25519KeyPair(error);
    core::SecureBytes privateKey(std::move(keyPair.privateKey));
    const Bytes serverObjectId = randomBytes(kX25519KeySize, error);
    if (privateKey.size() != kX25519KeySize || keyPair.publicKey.size() != kX25519KeySize ||
        serverObjectId.size() != kX25519KeySize) {
        return material;
    }

    if (!copyLiveDhePrefix(&body, clientBody, error) ||
        !patchFirstX25519Object(&body, serverObjectId, keyPair.publicKey, error) ||
        !replacePacketHostAndResize(&body, localHostName, error)) {
        return material;
    }

    const Bytes serverObject = firstSerializedX25519Object(body);
    core::SecureBytes secret(deriveX25519SharedSecret(privateKey.asBytes(), clientPublic, error));
    if (secret.size() != kX25519KeySize)
        return material;

    Bytes salt(1, '\x01');
    salt += clientObject;
    salt += serverObject;

    core::SecureBytes sessionKey(deriveFromSecretAndSalt(secret.asBytes(), salt, 32, 1, "SHA512", error));
    if (sessionKey.size() != 32)
        return material;

    material.serverHelloBody = std::move(body);
    material.privateKey = std::move(privateKey);
    material.publicKey = std::move(keyPair.publicKey);
    material.sessionKeyId = std::move(sessionKeyId);
    material.sessionKey = std::move(sessionKey);
    material.clientObject = std::move(clientObject);
    material.serverObject = serverObject;
    material.clientPublicKey = std::move(clientPublic);
    return material;
}

PeerClientHelloMaterial makePeerClientHelloMaterial(const std::string& localHostName, std::string* error) {
    PeerClientHelloMaterial material;
    bool ok = false;
    Bytes body = hexToBytes(std::string(kClientHelloBodyTemplateHex), &ok, error);
    if (!ok)
        return material;

    auto keyPair = generateX25519KeyPair(error);
    core::SecureBytes privateKey(std::move(keyPair.privateKey));
    const Bytes clientObjectId = randomBytes(kX25519KeySize, error);
    if (privateKey.size() != kX25519KeySize || keyPair.publicKey.size() != kX25519KeySize ||
        clientObjectId.size() != kX25519KeySize) {
        return material;
    }

    if (!patchFirstX25519Object(&body, clientObjectId, keyPair.publicKey, error) ||
        !replacePacketHostAndResize(&body, localHostName, error)) {
        return material;
    }

    material.clientHelloBody = std::move(body);
    material.privateKey = std::move(privateKey);
    material.publicKey = std::move(keyPair.publicKey);
    return material;
}

static Bytes makePromoteConnectionBody(const std::string& hostName, std::string* error) {
    bool ok = false;
    Bytes body = hexToBytes(std::string(kPromoteConnectionBodyTemplateHex), &ok, error);
    if (!ok)
        return {};

    if (!replacePacketHostAndResize(&body, hostName, error))
        return {};

    return body;
}

Bytes makeClientHelloFrame(const Bytes& clientHelloBody, const Bytes& bootstrapKeyId, const Bytes& bootstrapKey,
                           std::string* error) {
    return makeWrappedMarconiFrame(clientHelloBody, kClientHelloPad, bootstrapKeyId, bootstrapKey, error);
}

Bytes makeServerHelloFrame(const Bytes& serverHelloBody, const Bytes& bootstrapKeyId, const Bytes& bootstrapKey,
                           std::string* error) {
    return makeWrappedMarconiFrame(serverHelloBody, kServerHelloPad, bootstrapKeyId, bootstrapKey, error);
}

Bytes makePromoteConnectionFrame(const std::string& hostName, const Bytes& bootstrapKeyId, const Bytes& bootstrapKey,
                                 std::string* error) {
    const Bytes body = makePromoteConnectionBody(hostName, error);
    if (body.empty())
        return {};
    return makeWrappedMarconiFrame(body, 30, bootstrapKeyId, bootstrapKey, error);
}

}  // namespace logi::flow::lib
