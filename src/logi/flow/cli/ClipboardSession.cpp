#include "logi/flow/cli/ClipboardSession.hpp"

#include "logi/flow/cli/CliClipboard.hpp"
#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/lib/FlowProtocol.hpp"

#include <vector>

namespace logi::flow::cli {

bool handleClipboardGlobalDataPacket(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                     const std::string& localHostName, ClipboardSyncState& clipboardState,
                                     const std::string& globalInnerClass, const Bytes& globalInnerPayload,
                                     std::ostream& out, std::ostream& err, const char* logPrefix) {
    const auto kind = logi::flow::lib::classifyClipboardPacket(globalInnerClass);
    if (kind == logi::flow::lib::ClipboardPacketKind::Unknown)
        return false;

    auto requestClipboardDataFromPeer = [&](std::uint32_t sequenceId, const std::string& formatName) {
        std::string msg;
        const Bytes reply = sendClipboardGetFormatDataFrame(sock, sessionKeyId, sessionKey, localHostName, sequenceId,
                                                            formatName, &msg);
        if (startsWith(reply, "ok")) {
            clipboardState.lastRequestedRemoteSequenceId = sequenceId;
            out << logPrefix << " " << msg << "\n";
            return;
        }
        err << logPrefix << " " << trim(std::string(reply.begin(), reply.end())) << "\n";
    };

    auto replyClipboardDataToPeer = [&](std::uint32_t sequenceId, const std::string& formatName) {
        std::string msg;
        const Bytes reply = sendClipboardFormatDataReply(sock, sessionKeyId, sessionKey, localHostName, clipboardState,
                                                         sequenceId, formatName, &msg);
        if (startsWith(reply, "ok")) {
            out << logPrefix << " " << msg << "\n";
            return;
        }
        err << logPrefix << " " << trim(std::string(reply.begin(), reply.end())) << "\n";
    };

    switch (kind) {
        case logi::flow::lib::ClipboardPacketKind::Update: {
            std::uint32_t sequenceId = 0;
            std::vector<std::string> formats;
            if (!logi::flow::lib::parseClipboardUpdatePayload(globalInnerPayload, &sequenceId, &formats)) {
                err << "failed to parse " << logPrefix << " ClipboardUpdatePacket\n";
                break;
            }
            const auto preferredFormat = preferredClipboardFormat(formats);
            if (!preferredFormat.has_value()) {
                out << logPrefix << " clipboard update seq=" << sequenceId << " without supported formats\n";
                break;
            }
            out << logPrefix << " clipboard update seq=" << sequenceId
                << " preferredFormat=" << preferredFormat.value() << "\n";
            if (clipboardState.lastRequestedRemoteSequenceId != sequenceId)
                requestClipboardDataFromPeer(sequenceId, preferredFormat.value());
            break;
        }
        case logi::flow::lib::ClipboardPacketKind::GetFormatData: {
            std::uint32_t sequenceId = 0;
            std::string formatName;
            if (!logi::flow::lib::parseGetFormatDataPayload(globalInnerPayload, &sequenceId, &formatName)) {
                err << "failed to parse " << logPrefix << " GetFormatDataPacket\n";
                break;
            }
            out << logPrefix << " clipboard request seq=" << sequenceId << " format=" << formatName << "\n";
            replyClipboardDataToPeer(sequenceId, formatName);
            break;
        }
        case logi::flow::lib::ClipboardPacketKind::FormatData: {
            std::uint32_t sequenceId = 0;
            std::string formatName;
            Bytes data;
            if (!logi::flow::lib::parseFormatDataPayload(globalInnerPayload, &sequenceId, &formatName, &data)) {
                err << "failed to parse " << logPrefix << " FormatDataPacket\n";
                break;
            }
            clipboardState.rememberRemote(sequenceId, formatName, data);
            out << logPrefix << " clipboard data seq=" << sequenceId << " format=" << formatName
                << " bytes=" << data.size() << "\n";
            break;
        }
        default:
            break;
    }

    return true;
}

}  // namespace logi::flow::cli
