#pragma once

#include "core/Result.hpp"
#include "core/SecureBytes.hpp"
#include "logi/flow/ClipboardLimits.hpp"
#include "logi/flow/lib/protocol/MarconiCrypto.hpp"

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

struct SetOwnerPayload {
    std::string previousHostName;
    std::uint8_t previousOs = 0;
    std::string currentHostName;
    std::uint8_t currentOs = 0;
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
    // Legacy source-compatibility field. Native rows are always full; parsers
    // leave this false and serializers never omit the channel fields.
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
    std::uint8_t dataEndianness = 2;  ///< Buffer endian: 0 unknown, 1 little, 2 network/big.
};

/// \struct FileDescriptor
/// \brief Metadata for a single file in a file clipboard transfer.
/// Directory::Entry v1: filesystem, type, name, attributes/posix mode,
/// signed creation/status, access, modification dates (Unix seconds), SizeT size.
struct FileDescriptor {
    enum FileSystem : std::uint8_t { Windows = 0, POSIX = 1 };
    enum EntryType : std::uint8_t { Invalid = 0, File = 1, Folder = 2, Link = 3 };
    union {
        std::uint8_t fileSystem = Windows;
        std::uint8_t flags;  ///< Deprecated alias, NOT a directory flag.
    };
    union {
        std::uint8_t entryType = File;
        std::uint8_t hasEntry;  ///< Deprecated alias, NOT entry presence.
    };
    std::string fileName;
    std::string filePath;  ///< Full path (from FileDescriptorsPacket, used in GetFileDataPacket)
    std::uint32_t attributes = 0;
    std::int32_t mode = 0;  ///< POSIX branch only.
    union {
        std::int64_t creationTime = 0;
        std::int64_t creationDate;
        std::int64_t lastStatusTime;
        std::int64_t lastStatusDate;
    };
    union {
        std::int64_t lastWriteTime = 0;
        std::int64_t lastModifiedDate;
    };
    union {
        std::int64_t lastAccessTime = 0;
        std::int64_t lastAccessedDate;
    };
    union {
        std::uint64_t fileSize = 0;
        std::uint64_t fullSize;
    };
    // Local-only identity of the source file. These values are never
    // serialized; they prevent a later GetFileData request from following a
    // replaced path to an unrelated file.
    std::uint64_t sourceDevice = 0;
    std::uint64_t sourceInode = 0;
    // Local-only nanosecond modification/change identity of the advertisement.
    // Never serialized or compared with peer-provided descriptor metadata.
    std::int64_t sourceMtimeSeconds = 0;
    std::int64_t sourceMtimeNanoseconds = 0;
    std::int64_t sourceCtimeSeconds = 0;
    std::int64_t sourceCtimeNanoseconds = 0;
};

inline constexpr std::uint64_t kMaxClipboardFileSize = ::logi::flow::kMaxClipboardTransferBytes;
inline constexpr std::uint64_t kMaxClipboardTransferSize = ::logi::flow::kMaxClipboardTransferBytes;
inline constexpr std::size_t kMaxClipboardTextSize =
    static_cast<std::size_t>(::logi::flow::kMaxClipboardTransferBytes);
inline constexpr std::size_t kMaxClipboardFileCount = ::logi::flow::kMaxClipboardFileCount;
inline constexpr std::uint32_t kDefaultClipboardRequestedCount = 8 * 1024 * 1024;
enum class ClipboardSenderOS : std::uint8_t { Unknown = 0, Windows = 1, Linux = 2, OSX = 3 };

/// \struct FileDescriptorsPayload
/// \brief Payload of a FileDescriptorsPacket.
/// Wire format:
///   SizeT string hostName
///   SizeT string clipboardId
///   SizeT string requestId
///   SizeT descriptorCount
///   SizeT string filePath (full path)
///   FARS!Directory::Entry (per descriptor)
///   u8 senderOS (SystemInfo enum, NOT Directory::Entry filesystem enum)
struct FileDescriptorsPayload {
    std::string hostName;
    std::string clipboardId;
    std::string requestId;
    std::vector<FileDescriptor> descriptors;
    ClipboardSenderOS senderOS = ClipboardSenderOS::Linux;
};

/// \struct GetFileDescriptorsPayload
/// \brief Payload of a GetFileDescriptorsPacket.
/// Wire format:
///   SizeT string hostName
///   SizeT string clipboardId
///   SizeT string requestId
///   bool topLevelOnly
struct GetFileDescriptorsPayload {
    std::string hostName;
    std::string clipboardId;
    std::string requestId;
    bool topLevelOnly = false;
};

struct GetFolderFileDescriptorsPayload {
    std::string hostName;
    std::string clipboardId;
    std::string requestId;
    std::string folderPath;
    bool topLevelOnly = false;
};

/// \struct GetFileDataPayload
/// \brief Payload of a GetFileDataPacket.
/// Wire format:
///   SizeT string hostName
///   SizeT string clipboardId
///   SizeT string requestId
///   SizeT string filePath
///   FARS!Directory::Entry
///   u64 BE offset, u32 BE requestedCount
struct GetFileDataPayload {
    std::string hostName;
    std::string clipboardId;
    std::string requestId;
    std::string filePath;
    FileDescriptor descriptor;
    std::uint64_t offset = 0;
    union {
        std::uint32_t requestedCount = 0;
        std::uint32_t totalSize;  ///< Deprecated RANGE-count alias, NOT full size.
    };
};

/// \struct FileDataPayload
/// \brief Payload of a FileDataPacket.
/// Wire format:
///   SizeT string hostName
///   SizeT string clipboardId
///   SizeT string requestId
///   SizeT string filePath
///   FARS!Directory::Entry
///   u64 BE offset, u32 BE requestedCount (NOT full file size)
///   serialized Buffer containing zlib-compressed file data
struct FileDataPayload {
    std::string hostName;
    std::string clipboardId;
    std::string requestId;
    std::string filePath;
    FileDescriptor descriptor;
    std::uint64_t offset = 0;
    union {
        std::uint32_t requestedCount = 0;
        std::uint32_t totalSize;  ///< Deprecated RANGE-count alias, NOT full size.
    };
    Bytes data;  ///< Decompressed file data
    std::uint8_t dataEndianness = 2;
};

struct ClipboardTracebackLocation {
    std::string sourceFile;
    std::string function;
    std::uint32_t line = 0;
    std::string buildTime;
};

/// \struct ErrorPayload
/// \brief Payload of an ErrorPacket.
struct ErrorPayload {
    std::string hostName;
    std::string clipboardId;
    std::string requestId;
    std::string message;
    std::uint32_t errorCode = 0;
    std::vector<ClipboardTracebackLocation> traceback;
};

[[nodiscard]] Bytes encodeSizeT(std::uint64_t value);
[[nodiscard]] Bytes makeDeviceIdentityFromUniq(std::string_view uniq);
void setConfiguredDeviceIdentity(Bytes identity);
// Native Settings keyboard ID/serial, supplied from verified device metadata.
// Empty clears it; an unknown identity must not advertise a captured keyboard.
void setConfiguredKeyboardIdentity(Bytes identity);
[[nodiscard]] Bytes configuredKeyboardIdentity();
[[nodiscard]] std::optional<Bytes> parseSettingsKeyboardIdentity(const Bytes& payload);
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
enum class FrameReadStatus { Incomplete, Complete, Invalid };
// Receive policy, not a negotiated native frame size. Includes compressed
// clipboard content, bounded metadata and crypto framing overhead.
inline constexpr std::size_t kMaxMarconiFrameBytes = kMaxClipboardTextSize + (std::size_t{2} * 1024 * 1024);
[[nodiscard]] FrameReadStatus readOneFrame(Bytes* buffer, Bytes* frameBytes);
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

// Version 1 always contains three full peer rows, including vacant slots.
// Builders return empty bytes for unrepresentable/conflicting topologies.
[[nodiscard]] Bytes makeSettingsBody(const std::string& localHostName, std::uint32_t localChannel,
                                     const std::string& peerHostName, std::uint32_t peerChannel,
                                     std::uint32_t settingsCounter, bool peerEnabled, bool localEnabled,
                                     std::uint32_t localKeyboardChannel, std::uint32_t peerKeyboardChannel);
[[nodiscard]] Bytes makeSettingsBody(const std::string& localHostName, std::uint32_t localChannel,
                                     const std::string& peerHostName, std::uint32_t peerChannel,
                                     std::uint32_t settingsCounter, bool peerEnabled, bool localEnabled,
                                     std::uint32_t peerKeyboardChannel = 0);
[[nodiscard]] Bytes makeRemoveFromFlowSettingsBody(std::uint32_t localChannel, std::uint32_t peerChannel,
                                                   std::uint32_t settingsCounter);
// A template must contain exactly three distinct rows; an empty template uses
// the generic builder. isCompact never suppresses serialized channel fields.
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

// Native HeartbeatPacket contains two signed, big-endian 64-bit timestamps.
[[nodiscard]] Bytes buildHeartbeatBody(std::int64_t lastReceivedPacketTime, std::int64_t currentTime);
[[nodiscard]] Bytes makeInitiateFlowBody(std::uint32_t direction, float normalizedPosition);
[[nodiscard]] Bytes makeSetCurrentHostBody(std::uint32_t channel);
[[nodiscard]] Bytes makeSetOwnerBody(const std::string& localHostName);
[[nodiscard]] Bytes makeSetOwnerBody(const SetOwnerPayload& owner);
[[nodiscard]] core::Result<SetOwnerPayload> parseSetOwnerPayloadResult(const Bytes& payload);
[[nodiscard]] Bytes makeGlobalDataBody(const std::string& hostName, const Bytes& innerBody);
// Conservative outbound chunk policy. This is a sender choice, not the peer's
// negotiated tunnel maximum; each returned Bytes value is one encrypted Flow
// frame containing one native fragment. The receiver reassembles fragment data.
inline constexpr std::size_t kGlobalDataFragmentPayloadBytes = std::size_t{1024} * 1024;
[[nodiscard]] std::vector<Bytes> makeGlobalDataFrames(const std::string& hostName, const Bytes& innerBody,
                                                      const Bytes& sessionKeyId, const Bytes& sessionKey,
                                                      std::string* error = nullptr,
                                                      std::size_t fragmentPayloadBytes =
                                                          kGlobalDataFragmentPayloadBytes);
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
[[nodiscard]] Bytes makeRemoveFromFlowSettingsDeviceDataFrame(
    std::uint32_t localChannel, std::uint32_t peerChannel, std::uint32_t settingsCounter,
    const Bytes& bootstrapKeyId, const Bytes& bootstrapKey, const Bytes& kbdLinkTail, const Bytes& sessionKeyId,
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
[[nodiscard]] Bytes makeGlobalSetOwnerFrame(const std::string& senderHostName, const SetOwnerPayload& owner,
                                           const Bytes& sessionKeyId, const Bytes& sessionKey,
                                           std::string* error = nullptr);
[[nodiscard]] Bytes makeHeartbeatFrame(std::int64_t lastReceivedPacketTime, std::int64_t currentTime,
                                       const Bytes& sessionKeyId, const Bytes& sessionKey,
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
// Clipboard *Frame builders return a wire bundle: one or more concatenated
// encrypted frames containing ordered GlobalData fragments. Enqueue the bundle
// atomically in the session FIFO; it is not necessarily a single Marconi frame.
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
[[nodiscard]] core::Result<GetFolderFileDescriptorsPayload> parseGetFolderFileDescriptorsPayloadResult(const Bytes& payload);
[[nodiscard]] core::Result<GetFileDataPayload> parseGetFileDataPayloadResult(const Bytes& payload);
[[nodiscard]] core::Result<FileDataPayload> parseFileDataPayloadResult(const Bytes& payload);
[[nodiscard]] core::Result<ErrorPayload> parseErrorPayloadResult(const Bytes& payload);

// --- File clipboard packet builders ---

[[nodiscard]] Bytes makeFileDescriptorsBody(const std::string& hostName, const std::string& clipboardId,
                                            const std::string& requestId,
                                            const std::vector<FileDescriptor>& descriptors,
                                            ClipboardSenderOS senderOS = ClipboardSenderOS::Linux);
[[nodiscard]] Bytes makeGetFileDescriptorsBody(const std::string& hostName, const std::string& clipboardId,
                                               const std::string& requestId, bool topLevelOnly = false);
[[nodiscard]] Bytes makeGetFolderFileDescriptorsBody(const std::string& hostName, const std::string& clipboardId,
                                                    const std::string& requestId, const std::string& folderPath,
                                                    bool topLevelOnly = false);
[[nodiscard]] Bytes makeErrorBody(const ErrorPayload& error);
[[nodiscard]] Bytes makeGetFileDataBody(const std::string& hostName, const std::string& clipboardId,
                                        const std::string& requestId, const std::string& filePath,
                                         const FileDescriptor& descriptor, std::uint64_t offset = 0);
[[nodiscard]] Bytes makeGetFileDataBody(const std::string& hostName, const std::string& clipboardId,
                                      const std::string& requestId, const std::string& filePath,
                                      const FileDescriptor& descriptor, std::uint64_t offset,
                                      std::uint32_t requestedCount);
[[nodiscard]] Bytes makeFileDataBody(const std::string& hostName, const std::string& clipboardId,
                                     const std::string& requestId, const std::string& filePath,
                                      const FileDescriptor& descriptor, const Bytes& data, std::uint64_t offset = 0);
[[nodiscard]] Bytes makeFileDataBody(const std::string& hostName, const std::string& clipboardId,
                                   const std::string& requestId, const std::string& filePath,
                                   const FileDescriptor& descriptor, const Bytes& data, std::uint64_t offset,
                                   std::uint32_t requestedCount);
[[nodiscard]] Bytes makeFileDescriptorsFrame(const std::string& hostName, const std::string& clipboardId,
                                             const std::string& requestId,
                                             const std::vector<FileDescriptor>& descriptors, const Bytes& sessionKeyId,
                                          const Bytes& sessionKey, std::string* error = nullptr);
[[nodiscard]] Bytes makeGetFileDataFrame(const std::string& hostName, const std::string& clipboardId,
                                       const std::string& requestId, const std::string& filePath,
                                       const FileDescriptor& descriptor, std::uint64_t offset,
                                       std::uint32_t requestedCount, const Bytes& sessionKeyId,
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
[[nodiscard]] Bytes makeFileDataFrame(const std::string& hostName, const std::string& clipboardId,
                                    const std::string& requestId, const std::string& filePath,
                                    const FileDescriptor& descriptor, const Bytes& data, std::uint64_t offset,
                                    std::uint32_t requestedCount, const Bytes& sessionKeyId,
                                    const Bytes& sessionKey, std::string* error = nullptr);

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
