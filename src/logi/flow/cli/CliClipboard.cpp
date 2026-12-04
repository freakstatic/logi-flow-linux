#include "logi/flow/cli/CliClipboard.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/ClipboardSourceIdentity.hpp"
#include "logi/flow/cli/SocketUtil.hpp"

#include <fcntl.h>
#include <sys/stat.h>

#include <set>

namespace logi::flow::cli {

using logi::flow::lib::bytesToHex;
using logi::flow::lib::makeClipboardUpdateFrame;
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

}

Bytes sendClipboardControlFrames(AsyncSessionWriter& transport, const Bytes& sessionKeyId, const Bytes& sessionKey,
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

    if (transport.descriptor() < 0 || sessionKeyId.empty() || sessionKey.empty())
        return {"error no active Flow session\n"};

    const Bytes data = hexToBytes(hex);

    std::string error;
    const std::string token = makeClipboardToken(&error);
    if (token.empty())
        return {"error clipboard ID generation failed: " + error + "\n"};
    const std::string clipboardId = localHostName + token;
    const Bytes updateFrame =
        makeClipboardUpdateFrame(localHostName, clipboardId, {format}, sessionKeyId, sessionKey, &error);
    if (updateFrame.empty())
        return {"error ClipboardUpdate build/encrypt: " + error + "\n"};
    if (!transport.sendControlFrame(updateFrame))
        return {"error ClipboardUpdate write failed\n"};

    clipboardState.localFileDescriptors.clear();
    clipboardState.localFileClipboardId.clear();
    clipboardState.rememberLocal(clipboardId, format, data);

    if (message)
        *message = "sent ClipboardUpdatePacket clipboardId=" + clipboardId + " format=" + format +
                   " bytes=" + std::to_string(data.size()) + "; waiting for GetFormatDataPacket";
    return {"ok " + (message ? *message : std::string("clipboard sent")) + "\n"};
}

Bytes sendClipboardFileControlFrames(AsyncSessionWriter& transport, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                     const std::string& localHostName, ClipboardSyncState& clipboardState,
                                     const Args& tokens, std::string* message) {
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
    if (transport.descriptor() < 0 || sessionKeyId.empty() || sessionKey.empty())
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
    if (!transport.sendControlFrame(updateFrame))
        return {"error ClipboardUpdate write failed\n"};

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

}
