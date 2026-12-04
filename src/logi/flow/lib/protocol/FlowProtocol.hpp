#pragma once

#include "core/Result.hpp"
#include "core/SecureBytes.hpp"
#include "logi/flow/ClipboardLimits.hpp"
#include "logi/flow/lib/protocol/DevicePackets.hpp"
#include "logi/flow/lib/protocol/Discovery.hpp"
#include "logi/flow/lib/protocol/MarconiCrypto.hpp"
#include "logi/flow/lib/protocol/ProtocolIdentity.hpp"
#include "logi/flow/lib/protocol/Settings.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace logi::flow::lib {

inline constexpr char kBootstrapKeyHex[] = "1316ee2215da62321e1e7257104dc24fd6a865e90eca357aa663c66f93da7182";
inline constexpr char kBootstrapKeyIdHex[] = "10512c128c6053cea372259d74b8438e60e88d25e5ab463fed92bacde551f394";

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
inline constexpr int kServerHelloPad = 71;
inline constexpr int kClientHelloPad = 71;
inline constexpr int kClipboardGlobalPad = 15;

inline constexpr float kFlowEdgePositionReverse = 0.53294414f;
inline constexpr float kFlowEdgePositionForward = 0.56255794f;

enum class ClipboardPacketKind {
    Unknown,
    Update,
    FormatData,
    GetFormatData,
    Error,
    FileDescriptors,
    FileData,
    GetFileData,
    GetFileDescriptors,
    GetFolderFileDescriptors,
};

struct PeerServerHandshakeMaterial {
    Bytes serverHelloBody;
    logi::core::SecureBytes privateKey;
    Bytes publicKey;
    Bytes sessionKeyId;
    logi::core::SecureBytes sessionKey;
    Bytes clientObject;
    Bytes serverObject;
    Bytes clientPublicKey;
};

struct PeerClientHelloMaterial {
    Bytes clientHelloBody;
    logi::core::SecureBytes privateKey;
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
    std::uint8_t dataEndianness = 2;
};

struct FileDescriptor {
    enum FileSystem : std::uint8_t {
        Windows = 0,
        POSIX = 1
    };
    enum EntryType : std::uint8_t {
        Invalid = 0,
        File = 1,
        Folder = 2,
        Link = 3
    };
    std::uint8_t fileSystem = Windows;
    std::uint8_t entryType = File;
    std::string fileName;
    std::string filePath;
    std::uint32_t attributes = 0;
    std::int32_t mode = 0;
    std::int64_t creationTime = 0;
    std::int64_t lastWriteTime = 0;
    std::int64_t lastAccessTime = 0;
    std::uint64_t fileSize = 0;

    std::uint64_t sourceDevice = 0;
    std::uint64_t sourceInode = 0;

    std::int64_t sourceMtimeSeconds = 0;
    std::int64_t sourceMtimeNanoseconds = 0;
    std::int64_t sourceCtimeSeconds = 0;
    std::int64_t sourceCtimeNanoseconds = 0;
};

inline constexpr std::uint64_t kMaxClipboardFileSize = ::logi::flow::kMaxClipboardTransferBytes;
inline constexpr std::uint64_t kMaxClipboardTransferSize = ::logi::flow::kMaxClipboardTransferBytes;
inline constexpr std::size_t kMaxClipboardTextSize = static_cast<std::size_t>(::logi::flow::kMaxClipboardTransferBytes);
inline constexpr std::size_t kMaxClipboardFileCount = ::logi::flow::kMaxClipboardFileCount;
inline constexpr std::uint32_t kDefaultClipboardRequestedCount = 8 * 1024 * 1024;
enum class ClipboardSenderOS : std::uint8_t {
    Unknown = 0,
    Windows = 1,
    Linux = 2,
    OSX = 3
};

struct FileDescriptorsPayload {
    std::string hostName;
    std::string clipboardId;
    std::string requestId;
    std::vector<FileDescriptor> descriptors;
    ClipboardSenderOS senderOS = ClipboardSenderOS::Linux;
};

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

struct GetFileDataPayload {
    std::string hostName;
    std::string clipboardId;
    std::string requestId;
    std::string filePath;
    FileDescriptor descriptor;
    std::uint64_t offset = 0;
    std::uint32_t requestedCount = 0;
};

struct FileDataPayload {
    std::string hostName;
    std::string clipboardId;
    std::string requestId;
    std::string filePath;
    FileDescriptor descriptor;
    std::uint64_t offset = 0;
    std::uint32_t requestedCount = 0;
    Bytes data;
    std::uint8_t dataEndianness = 2;
};

struct ClipboardTracebackLocation {
    std::string sourceFile;
    std::string function;
    std::uint32_t line = 0;
    std::string buildTime;
};

struct ErrorPayload {
    std::string hostName;
    std::string clipboardId;
    std::string requestId;
    std::string message;
    std::uint32_t errorCode = 0;
    std::vector<ClipboardTracebackLocation> traceback;
};

[[nodiscard]] Bytes encodeSizeT(std::uint64_t value);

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

enum class FrameReadStatus {
    Incomplete,
    Complete,
    Invalid
};

inline constexpr std::size_t kMaxMarconiFrameBytes = kMaxClipboardTextSize + (std::size_t{2} * 1024 * 1024);
[[nodiscard]] FrameReadStatus readOneFrame(Bytes* buffer, Bytes* frameBytes);
[[nodiscard]] bool takeOneFrame(Bytes* buffer, Bytes* frameBytes);
[[nodiscard]] std::string extractPeerHostName(const Bytes& plaintext);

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

[[nodiscard]] Bytes buildHeartbeatBody(std::int64_t lastReceivedPacketTime, std::int64_t currentTime);
[[nodiscard]] Bytes makeInitiateFlowBody(std::uint32_t direction, float normalizedPosition);
[[nodiscard]] Bytes makeSetCurrentHostBody(std::uint32_t channel);
[[nodiscard]] Bytes makeSetOwnerBody(const std::string& localHostName);
[[nodiscard]] Bytes makeSetOwnerBody(const SetOwnerPayload& owner);
[[nodiscard]] core::Result<SetOwnerPayload> parseSetOwnerPayloadResult(const Bytes& payload);
[[nodiscard]] Bytes makeGlobalDataBody(const std::string& hostName, const Bytes& innerBody);

inline constexpr std::size_t kGlobalDataFragmentPayloadBytes = std::size_t{1024} * 1024;
[[nodiscard]] std::vector<Bytes> makeGlobalDataFrames(
    const std::string& hostName, const Bytes& innerBody, const Bytes& sessionKeyId, const Bytes& sessionKey,
    std::string* error = nullptr, std::size_t fragmentPayloadBytes = kGlobalDataFragmentPayloadBytes);
[[nodiscard]] bool parseGlobalDataPayload(const Bytes& payload, std::string* innerClass, Bytes* innerPayload,
                                          std::string* ownerHostName = nullptr);
[[nodiscard]] core::Result<GlobalDataPayload> parseGlobalDataPayloadResult(const Bytes& payload);
[[nodiscard]] Bytes makeClientHelloFrame(const Bytes& clientHelloBody, const Bytes& bootstrapKeyId,
                                         const Bytes& bootstrapKey, std::string* error = nullptr);
[[nodiscard]] Bytes makeServerHelloFrame(const Bytes& serverHelloBody, const Bytes& bootstrapKeyId,
                                         const Bytes& bootstrapKey, std::string* error = nullptr);
[[nodiscard]] Bytes makePromoteConnectionFrame(const std::string& hostName, const Bytes& bootstrapKeyId,
                                               const Bytes& bootstrapKey, std::string* error = nullptr);

[[nodiscard]] Bytes makeKeyboardLinkTail(const std::string& deviceUuid, const std::string& deviceType, int tailLength);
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

[[nodiscard]] core::Result<FileDescriptorsPayload> parseFileDescriptorsPayloadResult(const Bytes& payload);
[[nodiscard]] core::Result<GetFileDescriptorsPayload> parseGetFileDescriptorsPayloadResult(const Bytes& payload);
[[nodiscard]] core::Result<GetFolderFileDescriptorsPayload> parseGetFolderFileDescriptorsPayloadResult(
    const Bytes& payload);
[[nodiscard]] core::Result<GetFileDataPayload> parseGetFileDataPayloadResult(const Bytes& payload);
[[nodiscard]] core::Result<FileDataPayload> parseFileDataPayloadResult(const Bytes& payload);
[[nodiscard]] core::Result<ErrorPayload> parseErrorPayloadResult(const Bytes& payload);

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
                                      const Bytes& sessionKey, std::string* error = nullptr, std::uint64_t offset = 0);
[[nodiscard]] Bytes makeFileDataFrame(const std::string& hostName, const std::string& clipboardId,
                                      const std::string& requestId, const std::string& filePath,
                                      const FileDescriptor& descriptor, const Bytes& data, std::uint64_t offset,
                                      std::uint32_t requestedCount, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                      std::string* error = nullptr);

[[nodiscard]] bool extractClientHandshakeMaterial(const Bytes& clientBody, Bytes* clientPublicKey, Bytes* sessionKeyId,
                                                  Bytes* clientObject, std::string* error = nullptr);
[[nodiscard]] PeerServerHandshakeMaterial makePeerServerHelloMaterial(const Bytes& clientBody,
                                                                      const std::string& localHostName,
                                                                      std::string* error = nullptr);
[[nodiscard]] PeerClientHelloMaterial makePeerClientHelloMaterial(const std::string& localHostName,
                                                                  std::string* error = nullptr);

[[nodiscard]] Bytes extractDeviceDataSettingsTail(const Bytes& devicePayload, const Bytes& bootstrapKeyId);

}
