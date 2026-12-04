#include "logi/flow/cli/CliClipboard.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/ClipboardSourceIdentity.hpp"
#include "logi/flow/cli/SocketUtil.hpp"
#include "logi/flow/session/ClipboardSession.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <set>

namespace logi::flow::cli {

using logi::flow::lib::bytesToHex;
using logi::flow::lib::makeClipboardUpdateFrame;
using logi::flow::lib::makeFileDataFrame;
using logi::flow::lib::makeFileDescriptorsFrame;
using logi::flow::lib::makeFormatDataFrame;
using logi::flow::lib::makeGetFileDataFrame;
using logi::flow::lib::makeGetFileDescriptorsFrame;
using logi::flow::lib::makeGetFormatDataFrame;
using logi::flow::lib::randomBytes;

namespace {

std::string makeClipboardToken(std::string* error) {
    const Bytes tokenBytes = randomBytes(16, error);
    if (tokenBytes.size() != 16) {
        if (error && error->empty())
            *error = "random generator returned an invalid token length";
        return {};
    }
    return bytesToHex(tokenBytes);
}

}  // namespace

std::optional<std::string> preferredClipboardFormat(const std::vector<std::string>& formats) {
    return session::preferredClipboardFormat(formats);
}

namespace {

template <typename SendFrame>
Bytes advertiseClipboardText(const SendFrame& sendFrame, int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                             const std::string& localHostName, ClipboardSyncState& clipboardState, const Args& tokens,
                             std::string* message) {
    std::string hex = tokenValue(tokens, "hex");
    if (hex.empty())
        hex = tokenValue(tokens, "data");
    if (!isHexString(hex))
        return {"error clipboard requires even-length hex=<utf8-hex>\n"};

    std::string format = tokenValue(tokens, "format");
    if (format.empty())
        format = "text/plain";
    if (format.find(' ') != std::string::npos)
        return {"error clipboard format must not contain spaces\n"};

    if (sock < 0 || sessionKeyId.empty() || sessionKey.empty())
        return {"error no active Flow session\n"};

    const Bytes data = hexToBytes(hex);
    // Windows Logi Options+ expects the clipboardId to be prefixed with
    // the local hostname (e.g. "desktop-pcAe8e4729...").
    std::string error;
    const std::string token = makeClipboardToken(&error);
    if (token.empty())
        return {"error clipboard ID generation failed: " + error + "\n"};
    const std::string clipboardId = localHostName + token;
    const Bytes updateFrame =
        makeClipboardUpdateFrame(localHostName, clipboardId, {format}, sessionKeyId, sessionKey, &error);
    if (updateFrame.empty())
        return {"error ClipboardUpdate build/encrypt: " + error + "\n"};
    if (!sendFrame(updateFrame))
        return {"error ClipboardUpdate write failed\n"};

    clipboardState.localFileDescriptors.clear();
    clipboardState.localFileClipboardId.clear();
    clipboardState.rememberLocal(clipboardId, format, data);

    if (message)
        *message = "sent ClipboardUpdatePacket clipboardId=" + clipboardId + " format=" + format +
                   " bytes=" + std::to_string(data.size()) + "; waiting for GetFormatDataPacket";
    return {"ok " + (message ? *message : std::string("clipboard sent")) + "\n"};
}

template <typename SendFrame>
Bytes advertiseClipboardFiles(const SendFrame& sendFrame, int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                              const std::string& localHostName, ClipboardSyncState& clipboardState, const Args& tokens,
                              std::string* message) {
    // Paths are sent as hex to preserve whitespace and avoid ambiguity in
    // the whitespace-delimited local control protocol. Keep file=<path>
    // for simple CLI callers for backwards compatibility.
    std::vector<std::string> filePaths;
    for (const auto& token : tokens) {
        if (token.starts_with("file-hex=")) {
            const std::string hexPath = token.substr(9);
            if (!isHexString(hexPath))
                return {"error invalid file-hex path\n"};
            bool ok = false;
            const Bytes decoded = logi::flow::lib::hexToBytes(hexPath, &ok);
            if (!ok || decoded.empty() || decoded.find('\0') != Bytes::npos)
                return {"error invalid file-hex path\n"};
            filePaths.push_back(decoded);
        } else if (token.starts_with("file=")) {
            filePaths.push_back(token.substr(5));
        }
    }
    if (filePaths.empty())
        return {"error clipboard file requires file-hex=<utf8-hex-path>\n"};
    if (filePaths.size() > logi::flow::lib::kMaxClipboardFileCount)
        return {"error too many clipboard files\n"};
    if (sock < 0 || sessionKeyId.empty() || sessionKey.empty())
        return {"error no active Flow session\n"};

    std::vector<logi::flow::lib::FileDescriptor> descriptors;
    std::set<std::string> uniquePaths;
    std::uint64_t totalFileSize = 0;
    for (const auto& path : filePaths) {
        if (path.empty() || path.size() > 4096 || path.find('\0') != std::string::npos ||
            !uniquePaths.insert(path).second)
            return {"error invalid or duplicate clipboard file path\n"};
        struct stat st{};
        UniqueFd source(::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
        if (!source || fstat(source.get(), &st) != 0)
            return {"error cannot open regular clipboard file\n"};
        if (!S_ISREG(st.st_mode))
            return {"error clipboard file transfer supports regular files only: " + path + "\n"};
        if (st.st_size < 0 || static_cast<std::uint64_t>(st.st_size) > logi::flow::lib::kMaxClipboardFileSize ||
            static_cast<std::uint64_t>(st.st_size) > logi::flow::lib::kMaxClipboardTransferSize - totalFileSize)
            return {"error clipboard file set exceeds size limit\n"};
        totalFileSize += static_cast<std::uint64_t>(st.st_size);
        logi::flow::lib::FileDescriptor desc;
        desc.fileSystem = logi::flow::lib::FileDescriptor::POSIX;
        desc.entryType = logi::flow::lib::FileDescriptor::File;
        desc.mode = static_cast<std::int32_t>(st.st_mode);
        const auto lastSlash = path.find_last_of('/');
        desc.fileName = lastSlash != std::string::npos ? path.substr(lastSlash + 1) : path;
        if (desc.fileName.empty() || desc.fileName == "." || desc.fileName == "..")
            return {"error invalid clipboard file name\n"};
        desc.filePath = path;
        desc.creationTime = static_cast<std::int64_t>(st.st_ctim.tv_sec);
        desc.lastWriteTime = static_cast<std::int64_t>(st.st_mtim.tv_sec);
        desc.lastAccessTime = static_cast<std::int64_t>(st.st_atim.tv_sec);
        desc.fileSize = static_cast<std::uint64_t>(st.st_size);
        rememberClipboardSource(desc, st);
        descriptors.push_back(desc);
    }

    std::string error;
    const std::string token = makeClipboardToken(&error);
    if (token.empty())
        return {"error clipboard ID generation failed: " + error + "\n"};
    const std::string clipboardId = localHostName + token;
    const Bytes updateFrame =
        makeClipboardUpdateFrame(localHostName, clipboardId, {"file"}, sessionKeyId, sessionKey, &error);
    if (updateFrame.empty())
        return {"error ClipboardUpdate build/encrypt: " + error + "\n"};
    if (!sendFrame(updateFrame))
        return {"error ClipboardUpdate write failed\n"};

    // Commit only after the transport accepts the update (possibly queued).
    clipboardState.localFileDescriptors = std::move(descriptors);
    clipboardState.localFileClipboardId = clipboardId;
    clipboardState.localClipboardId.clear();
    clipboardState.localFormat = "file";
    clipboardState.localData.clear();

    if (message)
        *message = "sent ClipboardUpdatePacket clipboardId=" + clipboardState.localFileClipboardId +
                   " format=file files=" + std::to_string(clipboardState.localFileDescriptors.size());
    return {"ok " + (message ? *message : std::string("file clipboard sent")) + "\n"};
}

}  // namespace

Bytes sendClipboardControlFrames(AsyncSessionWriter& transport, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                 const std::string& localHostName, ClipboardSyncState& state, const Args& tokens,
                                 std::string* message) {
    return advertiseClipboardText([&transport](const Bytes& frame) { return transport.sendControlFrame(frame); },
                                  transport.descriptor(), sessionKeyId, sessionKey, localHostName, state, tokens,
                                  message);
}

Bytes sendClipboardControlFrames(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                 const std::string& localHostName, ClipboardSyncState& state, const Args& tokens,
                                 std::string* message) {
    return advertiseClipboardText([sock](const Bytes& frame) { return writeAll(sock, frame); }, sock, sessionKeyId,
                                  sessionKey, localHostName, state, tokens, message);
}

Bytes sendClipboardFileControlFrames(AsyncSessionWriter& transport, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                     const std::string& localHostName, ClipboardSyncState& state, const Args& tokens,
                                     std::string* message) {
    return advertiseClipboardFiles([&transport](const Bytes& frame) { return transport.sendControlFrame(frame); },
                                   transport.descriptor(), sessionKeyId, sessionKey, localHostName, state, tokens,
                                   message);
}

Bytes sendClipboardFileControlFrames(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                     const std::string& localHostName, ClipboardSyncState& state, const Args& tokens,
                                     std::string* message) {
    return advertiseClipboardFiles([sock](const Bytes& frame) { return writeAll(sock, frame); }, sock, sessionKeyId,
                                   sessionKey, localHostName, state, tokens, message);
}

Bytes sendClipboardGetFormatDataFrame(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                      const std::string& localHostName, const std::string& clipboardId,
                                      const std::string& formatName, std::string* message, std::string* requestIdOut) {
    if (requestIdOut)
        requestIdOut->clear();
    if (sock < 0 || sessionKeyId.empty() || sessionKey.empty())
        return {"error no active Flow session\n"};

    std::string error;
    const std::string requestId = makeClipboardToken(&error);
    if (requestId.empty())
        return {"error clipboard request ID generation failed: " + error + "\n"};
    const Bytes frame =
        makeGetFormatDataFrame(localHostName, clipboardId, requestId, formatName, sessionKeyId, sessionKey, &error);
    if (frame.empty())
        return {"error GetFormatData build/encrypt: " + error + "\n"};
    if (!writeAll(sock, frame))
        return {"error GetFormatData write failed\n"};

    if (requestIdOut)
        *requestIdOut = requestId;
    if (message)
        *message =
            "sent GetFormatDataPacket clipboardId=" + clipboardId + " requestId=" + requestId + " format=" + formatName;
    return {"ok " + (message ? *message : std::string("clipboard request sent")) + "\n"};
}

Bytes sendClipboardFormatDataReply(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                   const std::string& localHostName, ClipboardSyncState& clipboardState,
                                   const std::string& clipboardId, const std::string& requestId,
                                   const std::string& formatName, std::string* message) {
    if (sock < 0 || sessionKeyId.empty() || sessionKey.empty())
        return {"error no active Flow session\n"};

    if (clipboardId.empty() || clipboardState.localClipboardId != clipboardId || formatName.empty() ||
        clipboardState.localFormat != formatName)
        return {"error clipboard ID or format was not advertised\n"};

    const std::string& replyFormat = clipboardState.localFormat;
    std::string error;
    const Bytes frame = makeFormatDataFrame(localHostName, clipboardId, requestId, replyFormat,
                                            clipboardState.localData, sessionKeyId, sessionKey, &error);
    if (frame.empty())
        return {"error FormatData build/encrypt: " + error + "\n"};
    if (!writeAll(sock, frame))
        return {"error FormatData write failed\n"};

    if (message)
        *message = "sent FormatDataPacket clipboardId=" + clipboardId + " requestId=" + requestId +
                   " format=" + replyFormat + " bytes=" + std::to_string(clipboardState.localData.size());
    return {"ok " + (message ? *message : std::string("clipboard response sent")) + "\n"};
}

Bytes sendGetFileDescriptorsFrame(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                  const std::string& localHostName, const std::string& clipboardId,
                                  std::string* message, std::string* requestIdOut) {
    if (requestIdOut)
        requestIdOut->clear();
    if (sock < 0 || sessionKeyId.empty() || sessionKey.empty())
        return {"error no active Flow session\n"};

    std::string error;
    const std::string requestId = makeClipboardToken(&error);
    if (requestId.empty())
        return {"error clipboard request ID generation failed: " + error + "\n"};
    const Bytes frame =
        makeGetFileDescriptorsFrame(localHostName, clipboardId, requestId, sessionKeyId, sessionKey, &error);
    if (frame.empty())
        return {"error GetFileDescriptors build/encrypt: " + error + "\n"};
    if (!writeAll(sock, frame))
        return {"error GetFileDescriptors write failed\n"};

    if (requestIdOut)
        *requestIdOut = requestId;
    if (message)
        *message = "sent GetFileDescriptorsPacket clipboardId=" + clipboardId + " requestId=" + requestId;
    return {"ok " + (message ? *message : std::string("file descriptors request sent")) + "\n"};
}

Bytes sendGetFileDataFrame(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                           const std::string& localHostName, const std::string& clipboardId,
                           const std::string& filePath, const logi::flow::lib::FileDescriptor& descriptor,
                           std::string* message, std::string* requestIdOut) {
    if (requestIdOut)
        requestIdOut->clear();
    if (sock < 0 || sessionKeyId.empty() || sessionKey.empty())
        return {"error no active Flow session\n"};

    std::string error;
    const std::string requestId = makeClipboardToken(&error);
    if (requestId.empty())
        return {"error clipboard request ID generation failed: " + error + "\n"};
    const Bytes frame = makeGetFileDataFrame(localHostName, clipboardId, requestId, filePath, descriptor, sessionKeyId,
                                             sessionKey, &error);
    if (frame.empty())
        return {"error GetFileData build/encrypt: " + error + "\n"};
    if (!writeAll(sock, frame))
        return {"error GetFileData write failed\n"};

    if (requestIdOut)
        *requestIdOut = requestId;
    if (message)
        *message = "sent GetFileDataPacket clipboardId=" + clipboardId + " requestId=" + requestId +
                   " file=" + descriptor.fileName;
    return {"ok " + (message ? *message : std::string("file data request sent")) + "\n"};
}

Bytes sendFileDescriptorsReply(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                               const std::string& localHostName, ClipboardSyncState& clipboardState,
                               const std::string& clipboardId, const std::string& requestId, std::string* message) {
    if (sock < 0 || sessionKeyId.empty() || sessionKey.empty())
        return {"error no active Flow session\n"};

    std::string error;
    const Bytes frame = makeFileDescriptorsFrame(localHostName, clipboardId, requestId,
                                                 clipboardState.localFileDescriptors, sessionKeyId, sessionKey, &error);
    if (frame.empty())
        return {"error FileDescriptors build/encrypt: " + error + "\n"};
    if (!writeAll(sock, frame))
        return {"error FileDescriptors write failed\n"};

    if (message)
        *message = "sent FileDescriptorsPacket clipboardId=" + clipboardId + " requestId=" + requestId +
                   " count=" + std::to_string(clipboardState.localFileDescriptors.size());
    return {"ok " + (message ? *message : std::string("file descriptors sent")) + "\n"};
}

Bytes sendFileDataReply(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey, const std::string& localHostName,
                        const std::string& clipboardId, const std::string& requestId, const std::string& filePath,
                        const logi::flow::lib::FileDescriptor& descriptor, std::string* message,
                        std::uint64_t startOffset, std::optional<std::uint32_t> requestedCount) {
    if (sock < 0 || sessionKeyId.empty() || sessionKey.empty())
        return {"error no active Flow session\n"};

    if (filePath.empty() || descriptor.entryType != logi::flow::lib::FileDescriptor::File ||
        descriptor.fileSize > logi::flow::lib::kMaxClipboardFileSize)
        return {"error invalid local clipboard file request\n"};

    // Re-open without following a replacement symlink, then verify the inode
    // still matches the file that was advertised.
    UniqueFd source(::open(filePath.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    struct stat st{};
    if (!source || fstat(source.get(), &st) != 0 || !S_ISREG(st.st_mode))
        return {"error cannot open advertised clipboard file\n"};
    if (st.st_size < 0 || static_cast<std::uint64_t>(st.st_size) > logi::flow::lib::kMaxClipboardFileSize)
        return {"error clipboard file size is invalid or exceeds limit\n"};
    const std::uint64_t size = static_cast<std::uint64_t>(st.st_size);
    if (!clipboardSourceUnchanged(descriptor, st))
        return {"error clipboard file changed after it was advertised\n"};
    if (startOffset > size)
        return {"error requested clipboard file offset is out of range\n"};
    const auto count = requestedCount.value_or(static_cast<std::uint32_t>(
        std::min<std::uint64_t>(logi::flow::lib::kDefaultClipboardRequestedCount, size - startOffset)));
    if (count > logi::flow::lib::kDefaultClipboardRequestedCount)
        return {"error requested clipboard file range exceeds limit\n"};
    Bytes data(static_cast<std::size_t>(std::min<std::uint64_t>(count, size - startOffset)), '\0');
    std::size_t bytesRead = 0;
    while (bytesRead < data.size()) {
        const ssize_t readBytes = pread(source.get(), data.data() + bytesRead, data.size() - bytesRead,
                                        static_cast<off_t>(startOffset + bytesRead));
        if (readBytes < 0 && errno == EINTR)
            continue;
        if (readBytes <= 0)
            return {"error cannot read advertised clipboard file\n"};
        bytesRead += static_cast<std::size_t>(readBytes);
    }

    if (fstat(source.get(), &st) != 0 || !clipboardSourceUnchanged(descriptor, st))
        return {"error clipboard file changed while it was read\n"};
    std::string error;
    const Bytes frame = makeFileDataFrame(localHostName, clipboardId, requestId, filePath, descriptor, data,
                                          startOffset, count, sessionKeyId, sessionKey, &error);
    if (frame.empty())
        return {"error FileData build/encrypt: " + error + "\n"};
    if (!writeAll(sock, frame))
        return {"error FileData write failed\n"};

    if (message)
        *message = "sent FileDataPacket clipboardId=" + clipboardId + " requestId=" + requestId +
                   " file=" + descriptor.fileName + " bytes=" + std::to_string(data.size());
    return {"ok " + (message ? *message : std::string("file data sent")) + "\n"};
}

}  // namespace logi::flow::cli
