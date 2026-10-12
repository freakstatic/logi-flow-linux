#pragma once

#include "core/Result.hpp"
#include "core/SecureBytes.hpp"
#include "logi/flow/ClipboardLimits.hpp"
#include "logi/flow/lib/MarconiCrypto.hpp"

#include <cstdint>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace logi::flow::lib {

inline constexpr char kBootstrapKeyHex[] = "1316ee2215da62321e1e7257104dc24fd6a865e90eca357aa663c66f93da7182";
inline constexpr char kBootstrapKeyIdHex[] = "10512c128c6053cea372259d74b8438e60e88d25e5ab463fed92bacde551f394";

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
inline constexpr int kBeaconPad = 79;  // default trailing-pad for BeaconPacket
inline constexpr int kPingPad = 80;    // default trailing-pad for PingPacket
inline constexpr int kServerHelloPad = 71;
inline constexpr int kClientHelloPad = 71;
inline constexpr int kClipboardGlobalPad = 15;

// Per-variant trailing-pad sizes — each named for the *kind* of reply
// the daemon sends (e.g. the peer-discovery beacon we send back when
// answering a directed discovery on 59871 is shorter than the one we
// send to a broadcast discovery on 59870).
inline constexpr int kDiscoveryReplyBroadcastBeaconPad = 44;  // 59870 broadcast reply beacon
inline constexpr int kDiscoveryReplyBroadcastPingPad = 38;    // 59870 broadcast reply ping
inline constexpr int kDiscoveryReplyDirectedBeaconPad = 40;   // 59871 directed reply beacon
inline constexpr int kDiscoveryReplyDirectedPingPad = 62;     // 59871 directed reply ping
inline constexpr int kDiscoveryReplyPeerDiscoveryPad = 20;    // 59871 extra discovery on directed reply
inline constexpr int kDiscoveryReplyPeerBeaconPad = 29;       // 59871 extra beacon on directed reply

// Tail bytes that follow the BeaconPacket body.  e9de = "broadcast
// presence" variant; e9df = "directed peer reply" variant.
inline constexpr std::string_view kBeaconTailBroadcast = "e9de";
inline constexpr std::string_view kBeaconTailDirected = "e9df";

// Normalized edge positions for Flow edge-crossing (capture-derived).
inline constexpr float kFlowEdgePositionReverse = 0.53294414f;
inline constexpr float kFlowEdgePositionForward = 0.56255794f;

struct FarsPacket {
    std::string klass;
    Bytes payload;
};

struct GlobalDataPayload {
    std::string ownerHostName;
    FarsPacket inner;
};

struct DiscoveryObservation {
    Bytes keyId;
    std::string packetClass;
    std::string hostName;
    std::optional<std::uint32_t> flowChannel;
};

struct FlowChannelId {
    std::uint32_t raw = 0;

    constexpr explicit FlowChannelId(std::uint32_t value = 0) noexcept : raw(value) {}

    [[nodiscard]] constexpr std::uint32_t value() const noexcept { return raw; }
    [[nodiscard]] friend constexpr bool operator==(FlowChannelId, FlowChannelId) = default;
};

struct KeyboardChannelId {
    std::uint32_t raw = 0;

    constexpr explicit KeyboardChannelId(std::uint32_t value = 0) noexcept : raw(value) {}

    [[nodiscard]] constexpr std::uint32_t value() const noexcept { return raw; }
    [[nodiscard]] friend constexpr bool operator==(KeyboardChannelId, KeyboardChannelId) = default;
};

struct SettingsCounterValue {
    std::uint32_t raw = 0;

    constexpr explicit SettingsCounterValue(std::uint32_t value = 0) noexcept : raw(value) {}

    [[nodiscard]] constexpr std::uint32_t value() const noexcept { return raw; }
    [[nodiscard]] friend constexpr bool operator==(SettingsCounterValue, SettingsCounterValue) = default;
};

struct DeviceConnectInfo {
    std::uint32_t channel = 0;
    std::string hostName;
};

struct SettingsRow {
    bool isCompact = false;
    std::uint32_t channel = 0;
    std::uint32_t keyboardChannel = 0;
    std::string hostName;
    std::uint8_t enabled = 0;
};

struct SettingsReplyPlan {
    enum class Action {
        Reply,
        Defer,
        RemoveFromFlow,
    };

    Action action = Action::Defer;
    FlowChannelId localChannel;
    KeyboardChannelId localKeyboardChannel;
    FlowChannelId peerChannel;
    KeyboardChannelId peerKeyboardChannel;
    bool peerRowConfirmed = false;
    bool duplicateLocalRows = false;
};

// --- Clipboard protocol types ---

enum class ClipboardPacketKind {
    Unknown,
    Update,                    // ClipboardUpdatePacket
    FormatData,                // FormatDataPacket
    GetFormatData,             // GetFormatDataPacket
    Error,                     // ErrorPacket
    FileDescriptors,           // FileDescriptorsPacket
    FileData,                  // FileDataPacket
    GetFileData,               // GetFileDataPacket
    GetFileDescriptors,        // GetFileDescriptorsPacket
    GetFolderFileDescriptors,  // GetFolderFileDescriptorsPacket
};

struct PeerServerHandshakeMaterial {
    Bytes serverHelloBody;
    logi::core::SecureBytes privateKey;  // X25519 private key — zeroed on destruction
    Bytes publicKey;
    logi::core::SecureBytes sessionKeyId;  // session key id — zeroed on destruction
    logi::core::SecureBytes sessionKey;    // session key — zeroed on destruction
    Bytes clientObject;
    Bytes serverObject;
    Bytes clientPublicKey;
};

struct PeerClientHelloMaterial {
    Bytes clientHelloBody;
    logi::core::SecureBytes privateKey;  // X25519 private key — zeroed on destruction
    Bytes publicKey;
};

struct ClipboardUpdatePayload {
    std::string hostName;
    std::string clipboardId;
    std::vector<std::string> formats;
};

struct GetFormatDataPayload {
    std::string hostName;
    std::string clipboardId;
    std::string requestId;
    std::string formatName;
};

struct FormatDataPayload {
    std::string hostName;
    std::string clipboardId;
    std::string requestId;
    std::string formatName;
    Bytes data;
};

/// \struct FileDescriptor
/// \brief Metadata for a single file in a file clipboard transfer.
/// Wire format (inside FARS!Directory::Entry):
///   u8  flags (0 = file, 1 = directory)
///   u8  hasEntry (1 = entry present)
///   SizeT string fileName
///   u32 BE attributes (Windows FILE_ATTRIBUTE_*)
///   u64 BE creationTime (Unix timestamp)
///   u64 BE lastWriteTime (Unix timestamp)
///   u64 BE lastAccessTime (Unix timestamp)
///   SizeT fileSize (in bytes)
struct FileDescriptor {
    std::uint8_t flags = 0;
    std::uint8_t hasEntry = 1;
    std::string fileName;
    std::string filePath;  ///< Full path (from FileDescriptorsPacket, used in GetFileDataPacket)
    std::uint32_t attributes = 0;
    std::uint64_t creationTime = 0;
    std::uint64_t lastWriteTime = 0;
    std::uint64_t lastAccessTime = 0;
    std::uint64_t fileSize = 0;
    // Local-only identity of the source file. These values are never
    // serialized; they prevent a later GetFileData request from following a
    // replaced path to an unrelated file.
    std::uint64_t sourceDevice = 0;
    std::uint64_t sourceInode = 0;
};

inline constexpr std::uint64_t kMaxClipboardFileSize = ::logi::flow::kMaxClipboardTransferBytes;
inline constexpr std::uint64_t kMaxClipboardTransferSize = ::logi::flow::kMaxClipboardTransferBytes;
inline constexpr std::size_t kMaxClipboardTextSize =
    static_cast<std::size_t>(::logi::flow::kMaxClipboardTransferBytes);
inline constexpr std::size_t kMaxClipboardFileCount = ::logi::flow::kMaxClipboardFileCount;

/// \struct FileDescriptorsPayload
/// \brief Payload of a FileDescriptorsPacket.
/// Wire format:
///   SizeT string hostName
///   SizeT string clipboardId
///   SizeT string requestId
///   SizeT descriptorCount
///   SizeT string filePath (full path)
///   FARS!Directory::Entry (per descriptor)
struct FileDescriptorsPayload {
    std::string hostName;
    std::string clipboardId;
    std::string requestId;
    std::vector<FileDescriptor> descriptors;
};

/// \struct GetFileDescriptorsPayload
/// \brief Payload of a GetFileDescriptorsPacket.
/// Wire format:
///   SizeT string hostName
///   SizeT string clipboardId
///   SizeT string requestId
struct GetFileDescriptorsPayload {
    std::string hostName;
    std::string clipboardId;
    std::string requestId;
};

/// \struct GetFileDataPayload
/// \brief Payload of a GetFileDataPacket.
/// Wire format:
///   SizeT string hostName
///   SizeT string clipboardId
///   SizeT string requestId
///   SizeT string filePath
///   FARS!Directory::Entry
struct GetFileDataPayload {
    std::string hostName;
    std::string clipboardId;
    std::string requestId;
    std::string filePath;
    FileDescriptor descriptor;
    std::uint64_t offset = 0;
    std::uint32_t totalSize = 0;
};

/// \struct FileDataPayload
/// \brief Payload of a FileDataPacket.
/// Wire format:
///   SizeT string hostName
///   SizeT string clipboardId
///   SizeT string requestId
///   SizeT string filePath
///   FARS!Directory::Entry
///   u64 BE offset (always 0 for single-chunk)
///   u32 BE totalSize (file size)
///   \x02 SizeT(dataLen) \x01 SizeT(allocLen) SizeT(16) "DefaultAllocator"
///   <zlib-compressed file data>
struct FileDataPayload {
    std::string hostName;
    std::string clipboardId;
    std::string requestId;
    std::string filePath;
    FileDescriptor descriptor;
    std::uint64_t offset = 0;
    std::uint32_t totalSize = 0;
    Bytes data;  ///< Decompressed file data
};

/// \struct ErrorPayload
/// \brief Payload of an ErrorPacket.
struct ErrorPayload {
    std::string hostName;
    std::string clipboardId;
    std::string requestId;
    std::string message;
};

[[nodiscard]] Bytes encodeSizeT(std::uint64_t value);
[[nodiscard]] Bytes makeDeviceIdentityFromUniq(std::string_view uniq);
void setConfiguredDeviceIdentity(Bytes identity);
void clearConfiguredDeviceIdentity();
// Note: readEncodedSizeT is intentionally *not* `[[nodiscard]]` because its
// dominant call pattern is "I only want the encoded length written to the
// outparam".  Callers that need both the value and the length should check
// the return explicitly.
std::uint64_t readEncodedSizeT(const Bytes& data, int offset, int* encodedLength = nullptr);
[[nodiscard]] std::uint32_t readU32BeAt(const Bytes& data, int offset) noexcept;

[[nodiscard]] Bytes wrapPlaintext(const Bytes& body, int randomLength, std::string* error = nullptr);
[[nodiscard]] Bytes wrapPlaintextWithFlags(const Bytes& body, int randomLength, std::uint8_t flags,
                                           std::string* error = nullptr);
[[nodiscard]] Bytes wrapPacketBody(const Bytes& body, int randomLength, std::string* error = nullptr);
[[nodiscard]] Bytes wrapPacketBodyWithFlags(const Bytes& body, int randomLength, std::uint8_t flags,
                                            std::string* error = nullptr);
[[nodiscard]] Bytes makeWrappedMarconiFrame(const Bytes& body, int randomLength, const Bytes& keyId, const Bytes& key,
                                            std::string* error = nullptr);

[[nodiscard]] bool parseFarsPacket(const Bytes& body, FarsPacket* packet);
[[nodiscard]] bool parseFarsPacket(const Bytes& body, std::string* klass, Bytes* payload);
[[nodiscard]] core::Result<FarsPacket> parseFarsPacketResult(const Bytes& body);
[[nodiscard]] bool takeOneFrame(Bytes* buffer, Bytes* frameBytes);
[[nodiscard]] std::string extractPeerHostName(const Bytes& plaintext);

[[nodiscard]] std::optional<std::uint32_t> extractDiscoveryFlowChannel(const Bytes& payload);
[[nodiscard]] std::optional<DiscoveryObservation> parseDiscoveryDatagram(const Bytes& datagram,
                                                                         const Bytes& bootstrapKeyId,
                                                                         const Bytes& bootstrapKey);
[[nodiscard]] constexpr std::uint32_t nextFlowChannel(std::uint32_t senderChannel) noexcept {
    return (senderChannel >= 1 && senderChannel <= 3) ? (senderChannel == 3 ? 1u : senderChannel + 1) : 1u;
}

[[nodiscard]] constexpr std::uint32_t flowSlotFromLocalChannel(std::uint32_t localChannel) noexcept {
    return localChannel;
}

[[nodiscard]] constexpr std::uint32_t unsetSettingsKeyboardChannel() noexcept {
    return 0xffffffffu;
}

[[nodiscard]] constexpr std::uint32_t defaultSettingsKeyboardChannel(std::uint32_t localChannel) noexcept {
    const std::uint32_t flowSlot = flowSlotFromLocalChannel(localChannel);
    return flowSlot == 0 ? 1u : flowSlot;
}

[[nodiscard]] Bytes buildDiscoveryBody(std::uint32_t channel, std::uint8_t presenceFlag = 0);
[[nodiscard]] Bytes buildDiscoveryPlaintext(std::uint32_t channel, std::string* error = nullptr,
                                            std::uint8_t presenceFlag = 0, int randomLength = kDiscoveryPad);
[[nodiscard]] Bytes makeDiscoveryFrame(std::uint32_t channel, const Bytes& bootstrapKeyId, const Bytes& bootstrapKey,
                                       std::string* error = nullptr, std::uint8_t presenceFlag = 0,
                                       int randomLength = kDiscoveryPad);
[[nodiscard]] Bytes buildBeaconBody(const std::string& hostName, std::uint32_t channel, std::uint8_t presenceFlag = 0,
                                    const Bytes& tail = hexToBytes("e9de"));
[[nodiscard]] Bytes buildPingBody(const std::string& hostName, std::uint32_t channel, std::uint8_t presenceFlag = 0);
[[nodiscard]] Bytes makeBeaconFrame(const std::string& hostName, std::uint32_t channel, const Bytes& bootstrapKeyId,
                                    const Bytes& bootstrapKey, std::string* error = nullptr,
                                    std::uint8_t presenceFlag = 0, int randomLength = kBeaconPad,
                                    const Bytes& tail = hexToBytes("e9de"));
[[nodiscard]] Bytes makePingFrame(const std::string& hostName, std::uint32_t channel, const Bytes& bootstrapKeyId,
                                  const Bytes& bootstrapKey, std::string* error = nullptr,
                                  std::uint8_t presenceFlag = 0, int randomLength = kPingPad);

// --- Clipboard protocol ---

[[nodiscard]] ClipboardPacketKind classifyClipboardPacket(const std::string& farsClass);
[[nodiscard]] bool isClipboardPacket(const std::string& farsClass);

[[nodiscard]] bool parseClipboardUpdatePayload(const Bytes& payload, std::string* hostName, std::string* clipboardId,
                                               std::vector<std::string>* formats);
[[nodiscard]] bool parseClipboardUpdatePayload(const Bytes& payload, ClipboardUpdatePayload* parsed);
[[nodiscard]] core::Result<ClipboardUpdatePayload> parseClipboardUpdatePayloadResult(const Bytes& payload);
[[nodiscard]] bool parseGetFormatDataPayload(const Bytes& payload, std::string* hostName, std::string* clipboardId,
                                             std::string* requestId, std::string* formatName);
[[nodiscard]] bool parseGetFormatDataPayload(const Bytes& payload, GetFormatDataPayload* parsed);
[[nodiscard]] bool parseFormatDataPayload(const Bytes& payload, std::string* hostName, std::string* clipboardId,
                                          std::string* requestId, std::string* formatName, Bytes* data);
[[nodiscard]] bool parseFormatDataPayload(const Bytes& payload, FormatDataPayload* parsed);
[[nodiscard]] core::Result<FormatDataPayload> parseFormatDataPayloadResult(const Bytes& payload);

[[nodiscard]] Bytes makeDeviceConnectBody(const char* packetClass, const std::string& hostName, std::uint32_t channel);
[[nodiscard]] Bytes makeClientDeviceConnectBody(const std::string& hostName, std::uint32_t channel);
[[nodiscard]] Bytes makeServerDeviceConnectBody(const std::string& hostName, std::uint32_t channel);
[[nodiscard]] std::optional<DeviceConnectInfo> parseDeviceConnectPayload(const Bytes& payload);

[[nodiscard]] Bytes makeSettingsBody(const std::string& localHostName, std::uint32_t localChannel,
                                     const std::string& peerHostName, std::uint32_t peerChannel,
                                     std::uint32_t settingsCounter, bool peerEnabled, bool localEnabled,
                                     std::uint32_t localKeyboardChannel, std::uint32_t peerKeyboardChannel);
[[nodiscard]] Bytes makeSettingsBody(const std::string& localHostName, std::uint32_t localChannel,
                                     const std::string& peerHostName, std::uint32_t peerChannel,
                                     std::uint32_t settingsCounter, bool peerEnabled, bool localEnabled,
                                     std::uint32_t peerKeyboardChannel = 0);
[[nodiscard]] Bytes makeSettingsBodyFromTemplateRows(const std::vector<SettingsRow>& templateRows,
                                                     const std::string& localHostName, std::uint32_t localChannel,
                                                     std::uint32_t localKeyboardChannel,
                                                     const std::string& peerHostName, std::uint32_t peerChannel,
                                                     std::uint32_t peerKeyboardChannel, std::uint32_t settingsCounter,
                                                     bool peerEnabled, bool localEnabled);
[[nodiscard]] std::uint32_t settingsCounterFromPayload(const Bytes& payload, std::uint32_t fallback);
[[nodiscard]] std::vector<SettingsRow> parseSettingsRows(const Bytes& payload);
[[nodiscard]] SettingsReplyPlan analyzeSettingsReplyPlan(const std::vector<SettingsRow>& rows,
                                                         const std::string& localHostName, std::uint32_t localChannel,
                                                         const std::string& peerHostName, std::uint32_t peerChannel);

[[nodiscard]] Bytes buildHeartbeatBody(std::uint8_t counter);
[[nodiscard]] Bytes makeInitiateFlowBody(std::uint32_t direction, float normalizedPosition);
[[nodiscard]] Bytes makeSetCurrentHostBody(std::uint32_t channel);
[[nodiscard]] Bytes makeSetOwnerBody(const std::string& localHostName);
[[nodiscard]] Bytes makeGlobalDataBody(const std::string& hostName, const Bytes& innerBody);
[[nodiscard]] bool parseGlobalDataPayload(const Bytes& payload, std::string* innerClass, Bytes* innerPayload,
                                          std::string* ownerHostName = nullptr);
[[nodiscard]] core::Result<GlobalDataPayload> parseGlobalDataPayloadResult(const Bytes& payload);
[[nodiscard]] Bytes makeClientHelloFrame(const Bytes& clientHelloBody, const Bytes& bootstrapKeyId,
                                         const Bytes& bootstrapKey, std::string* error = nullptr);
[[nodiscard]] Bytes makeServerHelloFrame(const Bytes& serverHelloBody, const Bytes& bootstrapKeyId,
                                         const Bytes& bootstrapKey, std::string* error = nullptr);
[[nodiscard]] Bytes makePromoteConnectionFrame(const std::string& hostName, const Bytes& bootstrapKeyId,
                                               const Bytes& bootstrapKey, std::string* error = nullptr);

[[nodiscard]] Bytes makeDeviceDataBody(const Bytes& innerFrame, std::uint32_t channel);
[[nodiscard]] Bytes makeDeviceDataBody(const Bytes& innerFrame, std::uint32_t channel, const Bytes& kbdLinkTail);
[[nodiscard]] Bytes makeKeyboardLinkTail(const std::string& deviceUuid, const std::string& deviceType, int tailLength);
[[nodiscard]] Bytes makeDeviceDataPlaintextForInnerBody(const Bytes& innerBody, std::uint32_t outerChannel,
                                                        int innerRandomLength, int outerRandomLength,
                                                        const Bytes& bootstrapKeyId, const Bytes& bootstrapKey,
                                                        const Bytes& kbdLinkTail, std::string* error = nullptr);
[[nodiscard]] Bytes makeSettingsDeviceDataPlaintext(const std::string& localHostName, std::uint32_t localChannel,
                                                    const std::string& peerHostName, std::uint32_t peerChannel,
                                                    std::uint32_t settingsCounter, bool peerEnabled, bool localEnabled,
                                                    const Bytes& bootstrapKeyId, const Bytes& bootstrapKey,
                                                    const Bytes& kbdLinkTail, std::string* error = nullptr);
[[nodiscard]] Bytes makeSettingsDeviceDataPlaintext(const std::string& localHostName, std::uint32_t localChannel,
                                                    std::uint32_t localKeyboardChannel, const std::string& peerHostName,
                                                    std::uint32_t peerChannel, std::uint32_t peerKeyboardChannel,
                                                    std::uint32_t settingsCounter, bool peerEnabled, bool localEnabled,
                                                    const Bytes& bootstrapKeyId, const Bytes& bootstrapKey,
                                                    const Bytes& kbdLinkTail, std::string* error = nullptr);
[[nodiscard]] Bytes makeSettingsDeviceDataPlaintext(const std::string& localHostName, std::uint32_t localChannel,
                                                    const std::string& peerHostName, std::uint32_t peerChannel,
                                                    std::uint32_t peerKeyboardChannel, std::uint32_t settingsCounter,
                                                    bool peerEnabled, bool localEnabled, const Bytes& bootstrapKeyId,
                                                    const Bytes& bootstrapKey, const Bytes& kbdLinkTail,
                                                    std::string* error = nullptr);
[[nodiscard]] Bytes makeDeviceDataPlaintextForInnerBody(const Bytes& innerBody, std::uint32_t outerChannel,
                                                        int innerRandomLength, int outerRandomLength,
                                                        const Bytes& bootstrapKeyId, const Bytes& bootstrapKey,
                                                        std::string* error = nullptr);
[[nodiscard]] Bytes makeServerConnectDeviceDataPlaintext(const std::string& hostName, std::uint32_t channel,
                                                         const Bytes& bootstrapKeyId, const Bytes& bootstrapKey,
                                                         std::string* error = nullptr);
[[nodiscard]] Bytes makeServerConnectDeviceDataFrame(const std::string& hostName, std::uint32_t channel,
                                                     const Bytes& bootstrapKeyId, const Bytes& bootstrapKey,
                                                     const Bytes& sessionKeyId, const Bytes& sessionKey,
                                                     std::string* error = nullptr);
[[nodiscard]] Bytes makeClientConnectDeviceDataFrame(const std::string& hostName, std::uint32_t channel,
                                                     const Bytes& bootstrapKeyId, const Bytes& bootstrapKey,
                                                     const Bytes& sessionKeyId, const Bytes& sessionKey,
                                                     std::string* error = nullptr);
[[nodiscard]] Bytes makeSettingsDeviceDataPlaintext(const std::string& localHostName, std::uint32_t localChannel,
                                                    const std::string& peerHostName, std::uint32_t peerChannel,
                                                    std::uint32_t settingsCounter, bool peerEnabled, bool localEnabled,
                                                    const Bytes& bootstrapKeyId, const Bytes& bootstrapKey,
                                                    std::string* error = nullptr);
[[nodiscard]] Bytes makeSettingsDeviceDataFrame(const std::string& localHostName, std::uint32_t localChannel,
                                                const std::string& peerHostName, std::uint32_t peerChannel,
                                                std::uint32_t settingsCounter, bool peerEnabled, bool localEnabled,
                                                const Bytes& bootstrapKeyId, const Bytes& bootstrapKey,
                                                const Bytes& sessionKeyId, const Bytes& sessionKey,
                                                std::string* error = nullptr);
[[nodiscard]] Bytes makeSettingsDeviceDataFrame(const std::string& localHostName, std::uint32_t localChannel,
                                                std::uint32_t localKeyboardChannel, const std::string& peerHostName,
                                                std::uint32_t peerChannel, std::uint32_t peerKeyboardChannel,
                                                std::uint32_t settingsCounter, bool peerEnabled, bool localEnabled,
                                                const Bytes& bootstrapKeyId, const Bytes& bootstrapKey,
                                                const Bytes& kbdLinkTail, const Bytes& sessionKeyId,
                                                const Bytes& sessionKey, std::string* error = nullptr);
[[nodiscard]] Bytes makeSettingsDeviceDataFrameFromTemplateRows(
    const std::vector<SettingsRow>& templateRows, const std::string& localHostName, std::uint32_t localChannel,
    std::uint32_t localKeyboardChannel, const std::string& peerHostName, std::uint32_t peerChannel,
    std::uint32_t peerKeyboardChannel, std::uint32_t settingsCounter, bool peerEnabled, bool localEnabled,
    const Bytes& bootstrapKeyId, const Bytes& bootstrapKey, const Bytes& kbdLinkTail, const Bytes& sessionKeyId,
    const Bytes& sessionKey, std::string* error = nullptr);
[[nodiscard]] Bytes makeInitiateFlowDeviceDataPlaintext(std::uint32_t channel, std::uint32_t direction,
                                                        float normalizedPosition, int innerRandomLength,
                                                        int outerRandomLength, const Bytes& bootstrapKeyId,
                                                        const Bytes& bootstrapKey, std::string* error = nullptr);
[[nodiscard]] Bytes makeInitiateFlowDeviceDataFrame(std::uint32_t channel, std::uint32_t direction,
                                                    float normalizedPosition, int innerRandomLength,
                                                    int outerRandomLength, const Bytes& bootstrapKeyId,
                                                    const Bytes& bootstrapKey, const Bytes& sessionKeyId,
                                                    const Bytes& sessionKey, std::string* error = nullptr);
[[nodiscard]] Bytes makeInitiateFlowDeviceDataPlaintext(std::uint32_t channel, std::uint32_t direction,
                                                        float normalizedPosition, const Bytes& bootstrapKeyId,
                                                        const Bytes& bootstrapKey, std::string* error = nullptr);
[[nodiscard]] Bytes makeInitiateFlowDeviceDataFrame(std::uint32_t channel, std::uint32_t direction,
                                                    float normalizedPosition, const Bytes& bootstrapKeyId,
                                                    const Bytes& bootstrapKey, const Bytes& sessionKeyId,
                                                    const Bytes& sessionKey, std::string* error = nullptr);
[[nodiscard]] Bytes makeInitiateFlowDeviceDataPlaintext(std::uint32_t channel, bool reverseDirection,
                                                        const Bytes& bootstrapKeyId, const Bytes& bootstrapKey,
                                                        std::string* error = nullptr);
[[nodiscard]] Bytes makeInitiateFlowDeviceDataFrame(std::uint32_t channel, bool reverseDirection,
                                                    const Bytes& bootstrapKeyId, const Bytes& bootstrapKey,
                                                    const Bytes& sessionKeyId, const Bytes& sessionKey,
                                                    std::string* error = nullptr);
[[nodiscard]] Bytes makeSetCurrentHostDeviceDataPlaintext(std::uint32_t channel, const Bytes& bootstrapKeyId,
                                                          const Bytes& bootstrapKey, std::string* error = nullptr);
[[nodiscard]] Bytes makeSetCurrentHostDeviceDataFrame(std::uint32_t channel, const Bytes& bootstrapKeyId,
                                                      const Bytes& bootstrapKey, const Bytes& sessionKeyId,
                                                      const Bytes& sessionKey, std::string* error = nullptr);
[[nodiscard]] Bytes makeGlobalSetOwnerFrame(const std::string& localHostName, const Bytes& sessionKeyId,
                                            const Bytes& sessionKey, std::string* error = nullptr);
[[nodiscard]] Bytes makeHeartbeatFrame(std::uint8_t counter, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                       std::string* error = nullptr);
[[nodiscard]] Bytes makeHeartbeatEchoFrame(const Bytes& heartbeatBody, const Bytes& sessionKeyId,
                                           const Bytes& sessionKey, std::string* error = nullptr);

// --- Clipboard packet builders ---

[[nodiscard]] Bytes makeClipboardUpdateBody(const std::string& hostName, const std::string& clipboardId,
                                            const std::vector<std::string>& formatNames);
[[nodiscard]] Bytes makeFormatDataBody(const std::string& hostName, const std::string& clipboardId,
                                       const std::string& requestId, const std::string& formatName, const Bytes& data);
[[nodiscard]] Bytes makeGetFormatDataBody(const std::string& hostName, const std::string& clipboardId,
                                          const std::string& requestId, const std::string& formatName);
[[nodiscard]] Bytes makeClipboardUpdateFrame(const std::string& hostName, const std::string& clipboardId,
                                             const std::vector<std::string>& formatNames, const Bytes& sessionKeyId,
                                             const Bytes& sessionKey, std::string* error = nullptr);
[[nodiscard]] Bytes makeGetFormatDataFrame(const std::string& hostName, const std::string& clipboardId,
                                           const std::string& requestId, const std::string& formatName,
                                           const Bytes& sessionKeyId, const Bytes& sessionKey,
                                           std::string* error = nullptr);
[[nodiscard]] Bytes makeFormatDataFrame(const std::string& hostName, const std::string& clipboardId,
                                        const std::string& requestId, const std::string& formatName, const Bytes& data,
                                        const Bytes& sessionKeyId, const Bytes& sessionKey,
                                        std::string* error = nullptr);

// --- File clipboard packet parsers ---

[[nodiscard]] core::Result<FileDescriptorsPayload> parseFileDescriptorsPayloadResult(const Bytes& payload);
[[nodiscard]] core::Result<GetFileDescriptorsPayload> parseGetFileDescriptorsPayloadResult(const Bytes& payload);
[[nodiscard]] core::Result<GetFileDataPayload> parseGetFileDataPayloadResult(const Bytes& payload);
[[nodiscard]] core::Result<FileDataPayload> parseFileDataPayloadResult(const Bytes& payload);
[[nodiscard]] core::Result<ErrorPayload> parseErrorPayloadResult(const Bytes& payload);

// --- File clipboard packet builders ---

[[nodiscard]] Bytes makeFileDescriptorsBody(const std::string& hostName, const std::string& clipboardId,
                                            const std::string& requestId,
                                            const std::vector<FileDescriptor>& descriptors);
[[nodiscard]] Bytes makeGetFileDescriptorsBody(const std::string& hostName, const std::string& clipboardId,
                                               const std::string& requestId);
[[nodiscard]] Bytes makeGetFileDataBody(const std::string& hostName, const std::string& clipboardId,
                                        const std::string& requestId, const std::string& filePath,
                                        const FileDescriptor& descriptor);
[[nodiscard]] Bytes makeFileDataBody(const std::string& hostName, const std::string& clipboardId,
                                     const std::string& requestId, const std::string& filePath,
                                     const FileDescriptor& descriptor, const Bytes& data, std::uint64_t offset = 0);
[[nodiscard]] Bytes makeFileDescriptorsFrame(const std::string& hostName, const std::string& clipboardId,
                                             const std::string& requestId,
                                             const std::vector<FileDescriptor>& descriptors, const Bytes& sessionKeyId,
                                             const Bytes& sessionKey, std::string* error = nullptr);
[[nodiscard]] Bytes makeGetFileDescriptorsFrame(const std::string& hostName, const std::string& clipboardId,
                                                const std::string& requestId, const Bytes& sessionKeyId,
                                                const Bytes& sessionKey, std::string* error = nullptr);
[[nodiscard]] Bytes makeGetFileDataFrame(const std::string& hostName, const std::string& clipboardId,
                                         const std::string& requestId, const std::string& filePath,
                                         const FileDescriptor& descriptor, const Bytes& sessionKeyId,
                                         const Bytes& sessionKey, std::string* error = nullptr);
[[nodiscard]] Bytes makeFileDataFrame(const std::string& hostName, const std::string& clipboardId,
                                      const std::string& requestId, const std::string& filePath,
                                      const FileDescriptor& descriptor, const Bytes& data, const Bytes& sessionKeyId,
                                      const Bytes& sessionKey, std::string* error = nullptr,
                                      std::uint64_t offset = 0);

[[nodiscard]] bool extractClientHandshakeMaterial(const Bytes& clientBody, Bytes* clientPublicKey, Bytes* sessionKeyId,
                                                  Bytes* clientObject, std::string* error = nullptr);
[[nodiscard]] PeerServerHandshakeMaterial makePeerServerHelloMaterial(const Bytes& clientBody,
                                                                      const std::string& localHostName,
                                                                      std::string* error = nullptr);
[[nodiscard]] PeerClientHelloMaterial makePeerClientHelloMaterial(const std::string& localHostName,
                                                                  std::string* error = nullptr);

[[nodiscard]] bool extractDeviceDataInnerFrame(const Bytes& devicePayload, Bytes* innerFrame,
                                               std::string* error = nullptr);
[[nodiscard]] core::Result<Bytes> extractDeviceDataInnerFrameResult(const Bytes& devicePayload);
[[nodiscard]] bool decryptInnerDeviceData(const Bytes& devicePayload, const Bytes& bootstrapKeyId,
                                          const Bytes& bootstrapKey, std::string* innerClass, Bytes* innerPayload,
                                          std::string* error = nullptr);

// Pulls the 84-byte settings tail that follows the bootstrap-key-id'd
// inner frame inside a DeviceData payload.  Returns empty Bytes when
// the payload doesn't have the expected layout (no key id, inner
// frame truncated, or the tail would run past the end).  The tail
// itself is just copied out — no decryption.
[[nodiscard]] Bytes extractDeviceDataSettingsTail(const Bytes& devicePayload, const Bytes& bootstrapKeyId);

}  // namespace logi::flow::lib
