
#include "logi/flow/cli/CliClipboard.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/SocketUtil.hpp"

namespace logi::flow::cli {

using logi::flow::lib::makeClipboardUpdateFrame;
using logi::flow::lib::makeFormatDataFrame;
using logi::flow::lib::makeGetFormatDataFrame;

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

    std::uint32_t sequenceId = clipboardState.allocateLocalSequenceId();
    if (const std::string seqValue = tokenValue(tokens, "seq"); !seqValue.empty()) {
        auto parsed = parseInt(seqValue);
        if (!parsed || *parsed < 0)
            return Bytes("error invalid clipboard seq\n");
        sequenceId = static_cast<std::uint32_t>(*parsed);
    }

    const Bytes data = hexToBytes(hex);
    clipboardState.rememberLocal(sequenceId, format, data);

    if (sock < 0 || sessionKeyId.empty() || sessionKey.empty())
        return Bytes("error no active Flow session\n");

    std::string error;
    const Bytes updateFrame =
        makeClipboardUpdateFrame(localHostName, sequenceId, {format}, sessionKeyId, sessionKey, &error);
    if (updateFrame.empty())
        return Bytes("error ClipboardUpdate build/encrypt: " + error + "\n");
    if (writeAll(sock, updateFrame) <= 0)
        return Bytes("error ClipboardUpdate write failed\n");

    const Bytes dataFrame =
        makeFormatDataFrame(localHostName, sequenceId, format, data, sessionKeyId, sessionKey, &error);
    if (dataFrame.empty())
        return Bytes("error FormatData build/encrypt: " + error + "\n");
    if (writeAll(sock, dataFrame) <= 0)
        return Bytes("error FormatData write failed\n");

    if (message)
        *message = "sent ClipboardUpdatePacket + FormatDataPacket seq=" + std::to_string(sequenceId) +
                   " format=" + format + " bytes=" + std::to_string(data.size());
    return Bytes("ok " + (message ? *message : std::string("clipboard sent")) + "\n");
}

Bytes sendClipboardGetFormatDataFrame(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                      const std::string& localHostName, std::uint32_t sequenceId,
                                      const std::string& formatName, std::string* message) {
    if (sock < 0 || sessionKeyId.empty() || sessionKey.empty())
        return Bytes("error no active Flow session\n");

    std::string error;
    const Bytes frame =
        makeGetFormatDataFrame(localHostName, sequenceId, formatName, sessionKeyId, sessionKey, &error);
    if (frame.empty())
        return Bytes("error GetFormatData build/encrypt: " + error + "\n");
    if (writeAll(sock, frame) <= 0)
        return Bytes("error GetFormatData write failed\n");

    if (message)
        *message = "sent GetFormatDataPacket seq=" + std::to_string(sequenceId) + " format=" + formatName;
    return Bytes("ok " + (message ? *message : std::string("clipboard request sent")) + "\n");
}

Bytes sendClipboardFormatDataReply(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                   const std::string& localHostName, ClipboardSyncState& clipboardState,
                                   std::uint32_t sequenceId, const std::string& formatName, std::string* message) {
    if (sock < 0 || sessionKeyId.empty() || sessionKey.empty())
        return Bytes("error no active Flow session\n");

    const std::string replyFormat = !clipboardState.localFormat.empty() ? clipboardState.localFormat : formatName;
    std::string error;
    const Bytes frame = makeFormatDataFrame(localHostName, sequenceId, replyFormat, clipboardState.localData,
                                            sessionKeyId, sessionKey, &error);
    if (frame.empty())
        return Bytes("error FormatData build/encrypt: " + error + "\n");
    if (writeAll(sock, frame) <= 0)
        return Bytes("error FormatData write failed\n");

    if (message)
        *message = "sent FormatDataPacket seq=" + std::to_string(sequenceId) + " format=" + replyFormat +
                   " bytes=" + std::to_string(clipboardState.localData.size());
    return Bytes("ok " + (message ? *message : std::string("clipboard response sent")) + "\n");
}

}  // namespace logi::flow::cli
