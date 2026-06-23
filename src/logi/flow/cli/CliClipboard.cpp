#include "logi/flow/cli/CliClipboard.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/SocketUtil.hpp"

namespace logi::flow::cli {

using logi::flow::lib::bytesToHex;
using logi::flow::lib::makeClipboardUpdateFrame;
using logi::flow::lib::makeFormatDataFrame;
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
        return Bytes("error clipboard requires even-length hex=<utf8-hex>\n");

    std::string format = tokenValue(tokens, "format");
    if (format.empty())
        format = "text/plain";
    if (format.find(' ') != std::string::npos)
        return Bytes("error clipboard format must not contain spaces\n");

    const Bytes data = hexToBytes(hex);
    // Windows Logi Options+ expects the clipboardId to be prefixed with
    // the local hostname (e.g. "desktop-pcAe8e4729...").
    const std::string clipboardId = localHostName + makeClipboardToken();
    clipboardState.rememberLocal(clipboardId, format, data);

    if (sock < 0 || sessionKeyId.empty() || sessionKey.empty())
        return Bytes("error no active Flow session\n");

    std::string error;
    const Bytes updateFrame =
        makeClipboardUpdateFrame(localHostName, clipboardId, {format}, sessionKeyId, sessionKey, &error);
    if (updateFrame.empty())
        return Bytes("error ClipboardUpdate build/encrypt: " + error + "\n");
    if (writeAll(sock, updateFrame) <= 0)
        return Bytes("error ClipboardUpdate write failed\n");

    if (message)
        *message = "sent ClipboardUpdatePacket clipboardId=" + clipboardId +
                   " format=" + format + " bytes=" + std::to_string(data.size()) +
                   " dataHex=" + bytesToHex(data) +
                   "; waiting for GetFormatDataPacket";
    return Bytes("ok " + (message ? *message : std::string("clipboard sent")) + "\n");
}

Bytes sendClipboardGetFormatDataFrame(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                      const std::string& localHostName, const std::string& clipboardId,
                                      const std::string& formatName, std::string* message) {
    if (sock < 0 || sessionKeyId.empty() || sessionKey.empty())
        return Bytes("error no active Flow session\n");

    const std::string requestId = makeClipboardToken();
    std::string error;
    const Bytes frame =
        makeGetFormatDataFrame(localHostName, clipboardId, requestId, formatName, sessionKeyId, sessionKey, &error);
    if (frame.empty())
        return Bytes("error GetFormatData build/encrypt: " + error + "\n");
    if (writeAll(sock, frame) <= 0)
        return Bytes("error GetFormatData write failed\n");

    if (message)
        *message = "sent GetFormatDataPacket clipboardId=" + clipboardId + " requestId=" + requestId +
                   " format=" + formatName;
    return Bytes("ok " + (message ? *message : std::string("clipboard request sent")) + "\n");
}

Bytes sendClipboardFormatDataReply(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                   const std::string& localHostName, ClipboardSyncState& clipboardState,
                                   const std::string& clipboardId, const std::string& requestId,
                                   const std::string& formatName, std::string* message) {
    if (sock < 0 || sessionKeyId.empty() || sessionKey.empty())
        return Bytes("error no active Flow session\n");

    const std::string replyFormat = !clipboardState.localFormat.empty() ? clipboardState.localFormat : formatName;
    std::string error;
    const Bytes frame = makeFormatDataFrame(localHostName, clipboardId, requestId, replyFormat,
                                            clipboardState.localData, sessionKeyId, sessionKey, &error);
    if (frame.empty())
        return Bytes("error FormatData build/encrypt: " + error + "\n");
    if (writeAll(sock, frame) <= 0)
        return Bytes("error FormatData write failed\n");

    if (message)
        *message = "sent FormatDataPacket clipboardId=" + clipboardId + " requestId=" + requestId +
                   " format=" + replyFormat + " bytes=" + std::to_string(clipboardState.localData.size()) +
                   " dataHex=" + bytesToHex(clipboardState.localData);
    return Bytes("ok " + (message ? *message : std::string("clipboard response sent")) + "\n");
}

}  // namespace logi::flow::cli
