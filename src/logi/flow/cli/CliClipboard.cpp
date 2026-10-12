#include "logi/flow/cli/CliClipboard.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/SocketUtil.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>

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

std::string makeClipboardToken() {
    std::string error;
    const Bytes tokenBytes = randomBytes(16, &error);
    return tokenBytes.size() == 16 ? bytesToHex(tokenBytes) : std::string(32, '0');
}

}  // namespace

std::optional<std::string> preferredClipboardFormat(const std::vector<std::string>& formats) {
    for (const auto& format : formats) {
        if (format == "text/plain")
            return format;
    }
    for (const auto& format : formats) {
        if (startsWith(format, "text/plain"))
            return format;
    }
    for (const auto& format : formats) {
        if (format == "file")
            return format;
    }
    if (!formats.empty())
        return formats.front();
    return std::nullopt;
}

Bytes sendClipboardControlFrames(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                 const std::string& localHostName, ClipboardSyncState& clipboardState,
                                 const Args& tokens, std::string* message) {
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

    const Bytes data = hexToBytes(hex);
    clipboardState.localFileDescriptors.clear();
    clipboardState.localFileClipboardId.clear();
    // Windows Logi Options+ expects the clipboardId to be prefixed with
    // the local hostname (e.g. "desktop-pcAe8e4729...").
    const std::string clipboardId = localHostName + makeClipboardToken();
    clipboardState.rememberLocal(clipboardId, format, data);

    if (sock < 0 || sessionKeyId.empty() || sessionKey.empty())
        return {"error no active Flow session\n"};

    std::string error;
    const Bytes updateFrame =
        makeClipboardUpdateFrame(localHostName, clipboardId, {format}, sessionKeyId, sessionKey, &error);
    if (updateFrame.empty())
        return {"error ClipboardUpdate build/encrypt: " + error + "\n"};
    if (!writeAll(sock, updateFrame))
        return {"error ClipboardUpdate write failed\n"};

    if (message)
        *message = "sent ClipboardUpdatePacket clipboardId=" + clipboardId + " format=" + format +
                   " bytes=" + std::to_string(data.size()) + " dataHex=" + bytesToHex(data) +
                   "; waiting for GetFormatDataPacket";
    return {"ok " + (message ? *message : std::string("clipboard sent")) + "\n"};
}

Bytes sendClipboardFileControlFrames(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                     const std::string& localHostName, ClipboardSyncState& clipboardState,
                                     const Args& tokens, std::string* message) {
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

    // Build FileDescriptor structs from the file paths
    std::vector<logi::flow::lib::FileDescriptor> descriptors;
    std::uint64_t totalFileSize = 0;
    for (const auto& path : filePaths) {
        struct stat st;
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
        desc.flags = 0;
        desc.hasEntry = 1;
        // Extract just the filename from the path
        const auto lastSlash = path.find_last_of('/');
        desc.fileName = lastSlash != std::string::npos ? path.substr(lastSlash + 1) : path;
        if (desc.fileName.empty() || desc.fileName == "." || desc.fileName == "..")
            return {"error invalid clipboard file name\n"};
        desc.filePath = path;
        desc.attributes = 0x20;  // FILE_ATTRIBUTE_ARCHIVE
        desc.creationTime = static_cast<std::uint64_t>(st.st_ctim.tv_sec);
        desc.lastWriteTime = static_cast<std::uint64_t>(st.st_mtim.tv_sec);
        desc.lastAccessTime = static_cast<std::uint64_t>(st.st_atim.tv_sec);
        desc.fileSize = static_cast<std::uint64_t>(st.st_size);
        desc.sourceDevice = static_cast<std::uint64_t>(st.st_dev);
        desc.sourceInode = static_cast<std::uint64_t>(st.st_ino);
        descriptors.push_back(desc);
    }

    // Send ClipboardUpdatePacket(format=file) to the peer
    const std::string clipboardId = localHostName + makeClipboardToken();
    std::string error;
    const Bytes updateFrame = makeClipboardUpdateFrame(localHostName, clipboardId, {"file"}, sessionKeyId, sessionKey,
                                                       &error);
    if (updateFrame.empty())
        return {"error ClipboardUpdate build/encrypt: " + error + "\n"};
    if (!writeAll(sock, updateFrame))
        return {"error ClipboardUpdate write failed\n"};

    // Commit state only after the update was sent successfully.
    clipboardState.localFileDescriptors = std::move(descriptors);
    clipboardState.localFileClipboardId = clipboardId;
    clipboardState.localFormat = "file";
    clipboardState.localData.clear();

    if (message)
        *message = "sent ClipboardUpdatePacket clipboardId=" + clipboardState.localFileClipboardId +
                   " format=file files=" + std::to_string(clipboardState.localFileDescriptors.size());
    return {"ok " + (message ? *message : std::string("file clipboard sent")) + "\n"};
}

Bytes sendClipboardGetFormatDataFrame(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                      const std::string& localHostName, const std::string& clipboardId,
                                      const std::string& formatName, std::string* message) {
    if (sock < 0 || sessionKeyId.empty() || sessionKey.empty())
        return {"error no active Flow session\n"};

    const std::string requestId = makeClipboardToken();
    std::string error;
    const Bytes frame =
        makeGetFormatDataFrame(localHostName, clipboardId, requestId, formatName, sessionKeyId, sessionKey, &error);
    if (frame.empty())
        return {"error GetFormatData build/encrypt: " + error + "\n"};
    if (!writeAll(sock, frame))
        return {"error GetFormatData write failed\n"};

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

    const std::string replyFormat = !clipboardState.localFormat.empty() ? clipboardState.localFormat : formatName;
    std::string error;
    const Bytes frame = makeFormatDataFrame(localHostName, clipboardId, requestId, replyFormat,
                                            clipboardState.localData, sessionKeyId, sessionKey, &error);
    if (frame.empty())
        return {"error FormatData build/encrypt: " + error + "\n"};
    if (!writeAll(sock, frame))
        return {"error FormatData write failed\n"};

    if (message)
        *message = "sent FormatDataPacket clipboardId=" + clipboardId + " requestId=" + requestId +
                   " format=" + replyFormat + " bytes=" + std::to_string(clipboardState.localData.size()) +
                   " dataHex=" + bytesToHex(clipboardState.localData);
    return {"ok " + (message ? *message : std::string("clipboard response sent")) + "\n"};
}

Bytes sendGetFileDescriptorsFrame(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                  const std::string& localHostName, const std::string& clipboardId,
                                  std::string* message) {
    if (sock < 0 || sessionKeyId.empty() || sessionKey.empty())
        return {"error no active Flow session\n"};

    const std::string requestId = makeClipboardToken();
    std::string error;
    const Bytes frame =
        makeGetFileDescriptorsFrame(localHostName, clipboardId, requestId, sessionKeyId, sessionKey, &error);
    if (frame.empty())
        return {"error GetFileDescriptors build/encrypt: " + error + "\n"};
    if (!writeAll(sock, frame))
        return {"error GetFileDescriptors write failed\n"};

    if (message)
        *message = "sent GetFileDescriptorsPacket clipboardId=" + clipboardId + " requestId=" + requestId;
    return {"ok " + (message ? *message : std::string("file descriptors request sent")) + "\n"};
}

Bytes sendGetFileDataFrame(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                           const std::string& localHostName, const std::string& clipboardId,
                           const std::string& filePath, const logi::flow::lib::FileDescriptor& descriptor,
                           std::string* message, std::string* requestIdOut) {
    if (sock < 0 || sessionKeyId.empty() || sessionKey.empty())
        return {"error no active Flow session\n"};

    const std::string requestId = makeClipboardToken();
    if (requestIdOut)
        *requestIdOut = requestId;
    std::string error;
    const Bytes frame = makeGetFileDataFrame(localHostName, clipboardId, requestId, filePath, descriptor, sessionKeyId,
                                             sessionKey, &error);
    if (frame.empty())
        return {"error GetFileData build/encrypt: " + error + "\n"};
    if (!writeAll(sock, frame))
        return {"error GetFileData write failed\n"};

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
                        std::uint64_t startOffset) {
    if (sock < 0 || sessionKeyId.empty() || sessionKey.empty())
        return {"error no active Flow session\n"};

    if (filePath.empty() || descriptor.flags != 0 || descriptor.fileSize > logi::flow::lib::kMaxClipboardFileSize)
        return {"error invalid local clipboard file request\n"};

    // Re-open without following a replacement symlink, then verify the inode
    // still matches the file that was advertised.
    UniqueFd source(::open(filePath.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    struct stat st {};
    if (!source || fstat(source.get(), &st) != 0 || !S_ISREG(st.st_mode))
        return {"error cannot open advertised clipboard file\n"};
    if (st.st_size < 0 || static_cast<std::uint64_t>(st.st_size) > logi::flow::lib::kMaxClipboardFileSize)
        return {"error clipboard file size is invalid or exceeds limit\n"};
    const std::uint64_t size = static_cast<std::uint64_t>(st.st_size);
    if (size != descriptor.fileSize || static_cast<std::uint64_t>(st.st_dev) != descriptor.sourceDevice ||
        static_cast<std::uint64_t>(st.st_ino) != descriptor.sourceInode)
        return {"error clipboard file changed after it was advertised\n"};
    if (startOffset > size)
        return {"error requested clipboard file offset is out of range\n"};
    Bytes data(static_cast<std::size_t>(size - startOffset), '\0');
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

    std::string error;
    const Bytes frame = makeFileDataFrame(localHostName, clipboardId, requestId, filePath, descriptor, data,
                                          sessionKeyId, sessionKey, &error, startOffset);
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
