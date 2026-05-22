#pragma once

#include "flow/MarconiCrypto.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace logi::flow {

inline constexpr char kBootstrapKeyHex[] =
    "1316ee2215da62321e1e7257104dc24fd6a865e90eca357aa663c66f93da7182";
inline constexpr char kBootstrapKeyIdHex[] =
    "10512c128c6053cea372259d74b8438e60e88d25e5ab463fed92bacde551f394";

// Packet padding constants (capture-derived AES-GCM plaintext padding lengths).
inline constexpr int kServerConnectInnerPad = 81;
inline constexpr int kServerConnectOuterPad = 9;
inline constexpr int kSettingsInnerPad = 84;
inline constexpr int kSettingsOuterPad = 26;
inline constexpr int kInitiateFlowReverseInnerPad = 94;
inline constexpr int kInitiateFlowReverseOuterPad = 71;
inline constexpr int kInitiateFlowForwardInnerPad = 17;
inline constexpr int kInitiateFlowForwardOuterPad = 95;
inline constexpr int kSetCurrentHostInnerPad = 5;
inline constexpr int kSetCurrentHostOuterPad = 2;
inline constexpr int kHeartbeatPad = 33;
inline constexpr int kGlobalSetOwnerPad = 12;
inline constexpr int kDiscoveryPad = 95;
inline constexpr int kServerHelloPad = 71;
inline constexpr int kClipboardGlobalPad = 15;

// Normalized edge positions for Flow edge-crossing (capture-derived).
inline constexpr float kFlowEdgePositionReverse = 0.53294414f;
inline constexpr float kFlowEdgePositionForward  = 0.56255794f;

struct FarsPacket {
    std::string klass;
    Bytes payload;
};

struct DeviceConnectInfo {
    std::uint32_t channel = 0;
    std::string hostName;
};

struct SettingsRow {
    std::uint32_t channel = 0;
    std::uint32_t keyboardChannel = 0;
    std::string hostName;
    std::uint8_t enabled = 0;
};

struct X25519ObjectInfo {
    int start = -1;
    int payloadOffset = -1;
    int end = -1;
    int idOffset = -1;
    int keyOffset = -1;
    Bytes object;
    Bytes id;
    Bytes publicKey;
};

// --- Clipboard protocol types ---

enum class ClipboardPacketKind {
    Unknown,
    Update,             // ClipboardUpdatePacket
    FormatData,         // FormatDataPacket
    GetFormatData,      // GetFormatDataPacket
    Error,              // ErrorPacket
    FileDescriptors,    // FileDescriptorsPacket
    FileData,           // FileDataPacket
    GetFileData,        // GetFileDataPacket
    GetFileDescriptors, // GetFileDescriptorsPacket
    GetFolderFileDescriptors, // GetFolderFileDescriptorsPacket
};

struct PeerServerHandshakeMaterial {
    Bytes serverHelloBody;
    Bytes privateKey;
    Bytes publicKey;
    Bytes sessionKeyId;
    Bytes sessionKey;
    Bytes clientObject;
    Bytes serverObject;
    Bytes clientPublicKey;
};

struct PeerClientHelloMaterial {
    Bytes clientHelloBody;
    Bytes privateKey;
    Bytes publicKey;
};

struct PeerClientKeyExchangeMaterial {
    Bytes clientKeyExchangeBody;
    Bytes privateKey;
    Bytes publicKey;
    Bytes sessionKeyId;
    Bytes clientObject;
};

Bytes encodeSizeT(std::uint64_t value);
std::uint64_t readEncodedSizeT(const Bytes &data, int offset, int *encodedLength = nullptr);
void appendSizeT(Bytes *out, std::uint64_t value);
void appendU32Be(Bytes *out, std::uint32_t value);
std::uint32_t readU32BeAt(const Bytes &data, int offset);

Bytes wrapPlaintext(const Bytes &body, int randomLength, std::string *error = nullptr);
Bytes wrapPlaintextWithFlags(
    const Bytes &body,
    int randomLength,
    std::uint8_t flags,
    std::string *error = nullptr);
Bytes wrapPacketBody(const Bytes &body, int randomLength, std::string *error = nullptr);
Bytes wrapPacketBodyWithFlags(
    const Bytes &body,
    int randomLength,
    std::uint8_t flags,
    std::string *error = nullptr);

bool parseFarsPacket(const Bytes &body, FarsPacket *packet);
bool parseFarsPacket(const Bytes &body, std::string *klass, Bytes *payload);
std::string extractPeerHostName(const Bytes &plaintext);

std::optional<std::uint32_t> extractDiscoveryFlowChannel(const Bytes &payload);
std::uint32_t nextFlowChannel(std::uint32_t senderChannel);

Bytes buildDiscoveryBody(std::uint32_t channel, std::uint8_t presenceFlag = 0);
Bytes buildDiscoveryPlaintext(
    std::uint32_t channel,
    std::string *error = nullptr,
    std::uint8_t presenceFlag = 0,
    int randomLength = kDiscoveryPad);
Bytes buildBeaconBody(
    const std::string &hostName,
    std::uint32_t channel,
    std::uint8_t presenceFlag = 0,
    const Bytes &tail = hexToBytes("e9de"));
Bytes buildPingBody(
    const std::string &hostName,
    std::uint32_t channel,
    std::uint8_t presenceFlag = 0);

void appendF32Be(Bytes *out, float value);

// --- Clipboard protocol ---

ClipboardPacketKind classifyClipboardPacket(const std::string &farsClass);
bool isClipboardPacket(const std::string &farsClass);

bool parseClipboardUpdatePayload(
    const Bytes &payload,
    std::uint32_t *sequenceId,
    std::vector<std::string> *formats);
bool parseFormatDataPayload(
    const Bytes &payload,
    std::uint32_t *sequenceId,
    std::string *formatName,
    Bytes *data);

bool replacePacketHostAndResize(
    Bytes *body,
    const Bytes &oldHost,
    const std::string &hostName,
    std::string *error = nullptr);
bool replacePacketHostAndResize(
    Bytes *body,
    const std::string &hostName,
    std::string *error = nullptr);

Bytes makeDeviceConnectBody(
    const char *packetClass,
    const std::string &hostName,
    std::uint32_t channel);
Bytes makeClientDeviceConnectBody(const std::string &hostName, std::uint32_t channel);
Bytes makeServerDeviceConnectBody(const std::string &hostName, std::uint32_t channel);
std::optional<DeviceConnectInfo> parseDeviceConnectPayload(const Bytes &payload);

Bytes makeSettingsBody(
    const std::string &localHostName,
    std::uint32_t localChannel,
    const std::string &peerHostName,
    std::uint32_t peerChannel,
    std::uint32_t settingsCounter,
    bool peerEnabled,
    bool localEnabled,
    std::uint32_t peerKeyboardChannel = 0);
std::uint32_t settingsCounterFromPayload(const Bytes &payload, std::uint32_t fallback);
std::vector<SettingsRow> parseSettingsRows(const Bytes &payload);

Bytes buildHeartbeatBody(std::uint8_t counter);
Bytes makeInitiateFlowBody(std::uint32_t direction, float normalizedPosition);
Bytes makeSetCurrentHostBody(std::uint32_t channel);
Bytes makeSetOwnerBody(const std::string &localHostName);
Bytes makeGlobalDataBody(const std::string &hostName, const Bytes &innerBody);
Bytes makePromoteConnectionBody(const std::string &hostName, std::string *error = nullptr);

Bytes makeDeviceDataBody(const Bytes &innerFrame, std::uint32_t channel);
Bytes makeDeviceDataBody(const Bytes &innerFrame, std::uint32_t channel, const Bytes &kbdLinkTail);
Bytes makeKeyboardLinkTail(const std::string &deviceUuid, const std::string &deviceType, int tailLength);
Bytes makeDeviceDataPlaintextForInnerBody(
    const Bytes &innerBody,
    std::uint32_t outerChannel,
    int innerRandomLength,
    int outerRandomLength,
    const Bytes &bootstrapKeyId,
    const Bytes &bootstrapKey,
    const Bytes &kbdLinkTail,
    std::string *error = nullptr);
Bytes makeSettingsDeviceDataPlaintext(
    const std::string &localHostName,
    std::uint32_t localChannel,
    const std::string &peerHostName,
    std::uint32_t peerChannel,
    std::uint32_t settingsCounter,
    bool peerEnabled,
    bool localEnabled,
    const Bytes &bootstrapKeyId,
    const Bytes &bootstrapKey,
    const Bytes &kbdLinkTail,
    std::string *error = nullptr);
Bytes makeSettingsDeviceDataPlaintext(
    const std::string &localHostName,
    std::uint32_t localChannel,
    const std::string &peerHostName,
    std::uint32_t peerChannel,
    std::uint32_t peerKeyboardChannel,
    std::uint32_t settingsCounter,
    bool peerEnabled,
    bool localEnabled,
    const Bytes &bootstrapKeyId,
    const Bytes &bootstrapKey,
    const Bytes &kbdLinkTail,
    std::string *error = nullptr);
Bytes makeDeviceDataPlaintextForInnerBody(
    const Bytes &innerBody,
    std::uint32_t outerChannel,
    int innerRandomLength,
    int outerRandomLength,
    const Bytes &bootstrapKeyId,
    const Bytes &bootstrapKey,
    std::string *error = nullptr);
Bytes makeServerConnectDeviceDataPlaintext(
    const std::string &hostName,
    std::uint32_t channel,
    const Bytes &bootstrapKeyId,
    const Bytes &bootstrapKey,
    std::string *error = nullptr);
Bytes makeSettingsDeviceDataPlaintext(
    const std::string &localHostName,
    std::uint32_t localChannel,
    const std::string &peerHostName,
    std::uint32_t peerChannel,
    std::uint32_t settingsCounter,
    bool peerEnabled,
    bool localEnabled,
    const Bytes &bootstrapKeyId,
    const Bytes &bootstrapKey,
    std::string *error = nullptr);
Bytes makeInitiateFlowDeviceDataPlaintext(
    std::uint32_t channel,
    std::uint32_t direction,
    float normalizedPosition,
    int innerRandomLength,
    int outerRandomLength,
    const Bytes &bootstrapKeyId,
    const Bytes &bootstrapKey,
    std::string *error = nullptr);
Bytes makeInitiateFlowDeviceDataPlaintext(
    std::uint32_t channel,
    bool reverseDirection,
    const Bytes &bootstrapKeyId,
    const Bytes &bootstrapKey,
    std::string *error = nullptr);
Bytes makeSetCurrentHostDeviceDataPlaintext(
    std::uint32_t channel,
    const Bytes &bootstrapKeyId,
    const Bytes &bootstrapKey,
    std::string *error = nullptr);
Bytes makeGlobalSetOwnerPlaintext(
    const std::string &localHostName,
    std::string *error = nullptr);

// --- Clipboard packet builders ---

Bytes makeClipboardUpdateBody(
    std::uint32_t sequenceId,
    const std::vector<std::string> &formatNames);
Bytes makeFormatDataBody(
    std::uint32_t sequenceId,
    const std::string &formatName,
    const Bytes &data);
Bytes makeGetFormatDataBody(
    std::uint32_t sequenceId,
    const std::string &formatName);
Bytes makeGlobalClipboardPlaintext(
    const std::string &hostName,
    const Bytes &innerBody,
    int padLength = kClipboardGlobalPad,
    std::string *error = nullptr);

Bytes x25519ObjectMarker();
std::optional<X25519ObjectInfo> parseFirstX25519Object(
    const Bytes &body,
    int fromOffset = 0);
Bytes firstSerializedX25519Object(const Bytes &body);
bool patchFirstX25519Object(
    Bytes *body,
    const Bytes &objectId,
    const Bytes &publicKey,
    std::string *error = nullptr);
bool extractClientHandshakeMaterial(
    const Bytes &clientBody,
    Bytes *clientPublicKey,
    Bytes *sessionKeyId,
    Bytes *clientObject,
    std::string *error = nullptr);
bool copyLiveDhePrefix(
    Bytes *serverBody,
    const Bytes &clientBody,
    std::string *error = nullptr);
PeerServerHandshakeMaterial makePeerServerHelloMaterial(
    const Bytes &clientBody,
    const std::string &localHostName,
    std::string *error = nullptr);
PeerClientHelloMaterial makePeerClientHelloMaterial(
    const std::string &localHostName,
    std::string *error = nullptr);
PeerClientKeyExchangeMaterial makePeerClientKeyExchangeMaterial(
    std::string *error = nullptr);

bool extractDeviceDataInnerFrame(
    const Bytes &devicePayload,
    Bytes *innerFrame,
    std::string *error = nullptr);
bool decryptInnerDeviceData(
    const Bytes &devicePayload,
    const Bytes &bootstrapKeyId,
    const Bytes &bootstrapKey,
    std::string *innerClass,
    Bytes *innerPayload,
    std::string *error = nullptr);

} // namespace logi::flow
