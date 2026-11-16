
#pragma once

#include "logi/flow/cli/CliTypes.hpp"
#include "logi/flow/cli/ClipboardSyncState.hpp"

#include <optional>
#include <string>
#include <vector>

namespace logi::flow::cli {

class AsyncSessionWriter;

/// Advertise a clipboard entry with ClipboardUpdatePacket; the peer requests
/// its data separately with GetFormatDataPacket. Returns a
/// status line suitable for sending back over the control socket.
Bytes sendClipboardControlFrames(AsyncSessionWriter& transport, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                 const std::string& localHostName, ClipboardSyncState& clipboardState,
                                 const Args& tokens, std::string* message);
// Compatibility overload for callers without an explicitly owned session writer.
Bytes sendClipboardControlFrames(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                 const std::string& localHostName, ClipboardSyncState& clipboardState,
                                 const Args& tokens, std::string* message);

/// Handle a file clipboard copy: store file descriptors in the clipboard
/// state and send a ClipboardUpdatePacket(format=file) to the peer.
/// The file paths are extracted from file-hex=<utf8-hex-path> tokens.
Bytes sendClipboardFileControlFrames(AsyncSessionWriter& transport, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                     const std::string& localHostName, ClipboardSyncState& clipboardState,
                                     const Args& tokens, std::string* message);
// Compatibility overload for callers without an explicitly owned session writer.
Bytes sendClipboardFileControlFrames(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                     const std::string& localHostName, ClipboardSyncState& clipboardState,
                                     const Args& tokens, std::string* message);
[[nodiscard]] std::optional<std::string> preferredClipboardFormat(const std::vector<std::string>& formats);
[[nodiscard]] Bytes sendClipboardGetFormatDataFrame(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                                    const std::string& localHostName, const std::string& clipboardId,
                                                     const std::string& formatName, std::string* message,
                                                     std::string* requestIdOut = nullptr);
[[nodiscard]] Bytes sendClipboardFormatDataReply(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                                 const std::string& localHostName, ClipboardSyncState& clipboardState,
                                                 const std::string& clipboardId, const std::string& requestId,
                                                 const std::string& formatName, std::string* message);

/// Send a GetFileDescriptorsPacket to request file metadata from the peer.
Bytes sendGetFileDescriptorsFrame(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                  const std::string& localHostName, const std::string& clipboardId,
                                   std::string* message, std::string* requestIdOut = nullptr);

/// Send a GetFileDataPacket to request file content from the peer.
Bytes sendGetFileDataFrame(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                           const std::string& localHostName, const std::string& clipboardId,
                           const std::string& filePath, const logi::flow::lib::FileDescriptor& descriptor,
                           std::string* message, std::string* requestIdOut = nullptr);

/// Reply to a GetFileDescriptorsPacket with local file descriptors.
Bytes sendFileDescriptorsReply(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                               const std::string& localHostName, ClipboardSyncState& clipboardState,
                               const std::string& clipboardId, const std::string& requestId, std::string* message);

/// Reply to a GetFileDataPacket with local file data.
Bytes sendFileDataReply(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey, const std::string& localHostName,
                        const std::string& clipboardId, const std::string& requestId, const std::string& filePath,
                         const logi::flow::lib::FileDescriptor& descriptor, std::string* message,
                         std::uint64_t offset = 0, std::optional<std::uint32_t> requestedCount = std::nullopt);

}  // namespace logi::flow::cli
