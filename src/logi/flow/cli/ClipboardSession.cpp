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

    auto requestClipboardDataFromPeer = [&](const std::string& clipboardId, const std::string& formatName) {
        std::string msg;
        const Bytes reply = sendClipboardGetFormatDataFrame(sock, sessionKeyId, sessionKey, localHostName,
                                                            clipboardId, formatName, &msg);
        if (startsWith(reply, "ok")) {
            clipboardState.lastRequestedRemoteClipboardId = clipboardId;
            out << logPrefix << " " << msg << "\n";
            return;
        }
        err << logPrefix << " " << trim(std::string(reply.begin(), reply.end())) << "\n";
    };

    auto replyClipboardDataToPeer = [&](const std::string& clipboardId, const std::string& requestId,
                                        const std::string& formatName) {
        std::string msg;
        const Bytes reply = sendClipboardFormatDataReply(sock, sessionKeyId, sessionKey, localHostName, clipboardState,
                                                         clipboardId, requestId, formatName, &msg);
        if (startsWith(reply, "ok")) {
            out << logPrefix << " " << msg << "\n";
            return;
        }
        err << logPrefix << " " << trim(std::string(reply.begin(), reply.end())) << "\n";
    };

    switch (kind) {
        case logi::flow::lib::ClipboardPacketKind::Update: {
            std::string hostName, clipboardId;
            std::vector<std::string> formats;
            if (!logi::flow::lib::parseClipboardUpdatePayload(globalInnerPayload, &hostName, &clipboardId, &formats)) {
                err << "failed to parse " << logPrefix << " ClipboardUpdatePacket\n";
                break;
            }
            const auto preferredFormat = preferredClipboardFormat(formats);
            if (!preferredFormat.has_value()) {
                out << logPrefix << " clipboard update host=" << hostName << " clipboardId=" << clipboardId
                    << " without supported formats\n";
                break;
            }
            out << logPrefix << " clipboard update host=" << hostName << " clipboardId=" << clipboardId
                << " preferredFormat=" << preferredFormat.value() << "\n";
            if (clipboardState.lastRequestedRemoteClipboardId != clipboardId)
                requestClipboardDataFromPeer(clipboardId, preferredFormat.value());
            break;
        }
        case logi::flow::lib::ClipboardPacketKind::GetFormatData: {
            std::string hostName, clipboardId, requestId, formatName;
            if (!logi::flow::lib::parseGetFormatDataPayload(globalInnerPayload, &hostName, &clipboardId, &requestId,
                                                            &formatName)) {
                err << "failed to parse " << logPrefix << " GetFormatDataPacket\n";
                break;
            }
            out << logPrefix << " clipboard request host=" << hostName << " clipboardId=" << clipboardId
                << " requestId=" << requestId << " format=" << formatName << "\n";
            replyClipboardDataToPeer(clipboardId, requestId, formatName);
            break;
        }
        case logi::flow::lib::ClipboardPacketKind::FormatData: {
            std::string hostName, clipboardId, requestId, formatName;
            Bytes data;
            if (!logi::flow::lib::parseFormatDataPayload(globalInnerPayload, &hostName, &clipboardId, &requestId,
                                                        &formatName, &data)) {
                err << "failed to parse " << logPrefix << " FormatDataPacket\n";
                break;
            }
            clipboardState.rememberRemote(clipboardId, requestId, formatName, data);
            out << logPrefix << " clipboard data host=" << hostName << " clipboardId=" << clipboardId
                << " requestId=" << requestId << " format=" << formatName << " bytes=" << data.size() << "\n";
            break;
        }
        default:
            break;
    }

    return true;
}

}  // namespace logi::flow::cli
