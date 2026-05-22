
#include "logi/flow/cli/CliClipboard.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/SocketUtil.hpp"

namespace logi::flow::cli {

using logi::flow::lib::makeClipboardUpdateFrame;
using logi::flow::lib::makeFormatDataFrame;

Bytes sendClipboardControlFrames(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                 const std::string& localHostName, const Args& tokens, std::string* message) {
    if (sock < 0 || sessionKeyId.empty() || sessionKey.empty())
        return Bytes("error no active Flow session\n");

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

    std::uint32_t sequenceId = 1;
    if (const std::string seqValue = tokenValue(tokens, "seq"); !seqValue.empty()) {
        auto parsed = parseInt(seqValue);
        if (!parsed || *parsed < 0)
            return Bytes("error invalid clipboard seq\n");
        sequenceId = static_cast<std::uint32_t>(*parsed);
    }

    const Bytes data = hexToBytes(hex);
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

}  // namespace logi::flow::cli
