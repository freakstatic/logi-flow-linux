#include "logi/flow/cli/ControlDispatcher.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/SessionReadiness.hpp"
#include "logi/flow/control/FlowStatus.hpp"

#include <algorithm>
#include <sstream>

namespace logi::flow::cli {

using logi::flow::lib::flowSlotFromLocalChannel;

namespace {
void clearRemoteClipboardFiles(ClipboardSyncState& state) {
    state.remoteFilePending = false;
    state.remoteFileDescriptors.clear();
    state.remoteFiles.clear();
    state.remoteFileClipboardId.clear();
    state.remoteFileRequestId.clear();
}
}

void appendPeerSessionStatusFields(std::ostream& out, std::string_view prefix, int sessionFrames,
                                   const Bytes& sessionKeyId, const ClipboardSyncState& clipboardState,
                                   const PeerFlowState& peerFlow) {
    const bool fileClipboardActive = !clipboardState.remoteFileClipboardId.empty();
    out << ' ' << prefix << "sessionFrames=" << sessionFrames << ' ' << prefix
        << "sessionKeyId=" << bytesToHex(logi::flow::cli::left(sessionKeyId, 8)) << ' ' << prefix
        << "clipboardPending=" << (clipboardState.remotePending || fileClipboardActive ? 1 : 0) << ' ' << prefix
        << "clipboardId="
        << (fileClipboardActive ? clipboardState.remoteFileClipboardId : clipboardState.remoteClipboardId) << ' '
        << prefix << "clipboardFormat="
        << (fileClipboardActive ? "file" : (clipboardState.remotePending ? clipboardState.remoteFormat : ""));
    control::FlowStatus flowStatus;
    if (peerFlow.seen)
        flowStatus.move = control::FlowMove{peerFlow.seq, peerFlow.direction, peerFlow.position};
    if (peerFlow.ackSeen)
        flowStatus.acknowledgement = control::SwitchAcknowledgement{peerFlow.ackSeq, peerFlow.ackTarget};
    out << control::formatFlowStatus(flowStatus, prefix);
}

Bytes formatControlStatusBody(const ControlStatusView& view) {
    const bool paired = SessionReadiness::paired(view.peerState);
    const std::string_view statusPeerHostName =
        view.isConnected
            ? (!view.peerHostName.empty() ? view.peerHostName : std::string_view(view.peerState.peerHostName))
            : std::string_view(view.peerState.peerHostName);
    const bool statusPeerChannelKnown = view.peerChannelKnown || view.peerState.valid;
    const std::uint32_t statusPeerChannel = view.peerChannelKnown ? view.peerChannel : view.peerState.peerChannel;
    std::ostringstream r;
    r << "ok connected=" << (view.isConnected ? 1 : 0)
      << " ready=" << (view.isConnected && view.sessionReadyForUnpair ? 1 : 0) << " paired=" << (paired ? 1 : 0)
      << " advertising=" << (view.adState.advertisingActive(view.daemonStart) ? 1 : 0)
      << " pairing=" << (view.adState.pairingAdvertiseActive(view.daemonStart) ? 1 : 0)
      << " advertiseRemainingMs=" << view.adState.advertiseRemainingMs(view.daemonStart)
      << " peer=" << statusPeerHostName << " peerAddress=" << (view.peerState.valid ? view.peerState.peerAddress : "")
      << " peerChannel=" << (statusPeerChannelKnown ? std::to_string(statusPeerChannel) : "unknown")
      << " enabled=" << (view.peerState.enabled ? "true" : "false")
      << " peerEnabled=" << (view.peerState.enabled ? "true" : "false")
      << " flowEnabled=" << (view.flowServiceEnabled ? 1 : 0) << " flowChannel=" << view.localChannel
      << " flowSlot=" << flowSlotFromLocalChannel(static_cast<std::uint32_t>(view.localChannel));
    appendPeerSessionStatusFields(r, {}, view.sessionFrames, view.sessionKeyId, view.clipboardState, view.peerFlow);
    r << " flowOwnerKnown=" << (view.peerFlow.ownership.known() ? 1 : 0)
      << " flowOwnerHostHex=" << bytesToHex(view.peerFlow.ownership.host())
      << " flowOwnerOs=" << view.peerFlow.ownership.os() << " flowMouseLocal="
      << (view.peerFlow.ownership.localMouse().has_value() ? (*view.peerFlow.ownership.localMouse() ? "1" : "0")
                                                           : "unknown");
    return r.str();
}

ControlDispatchResult handleClipboardControl(const Args& tokens, ClipboardSyncState& clipboardState,
                                             std::ostream& out) {
    if (std::ranges::find(tokens.begin() + 1, tokens.end(), "pull") != tokens.end()) {
        std::ostringstream r;
        const std::string fileIndexValue = logi::flow::cli::tokenValue(tokens, "file-index");
        const std::string textOffsetValue = logi::flow::cli::tokenValue(tokens, "text-offset");
        const std::string lengthValue = logi::flow::cli::tokenValue(tokens, "length");
        const bool fileClipboardActive = !clipboardState.remoteFileClipboardId.empty();

        if (!fileIndexValue.empty() || !textOffsetValue.empty()) {
            const auto offset = logi::flow::cli::parseInt(
                fileIndexValue.empty() ? textOffsetValue : logi::flow::cli::tokenValue(tokens, "offset"));
            const auto length = logi::flow::cli::parseInt(lengthValue);
            if (!offset || *offset < 0 || !length || *length <= 0 ||
                *length > static_cast<int>(logi::flow::kClipboardChunkBytes))
                return Bytes("error invalid clipboard chunk range\n");

            if (!fileIndexValue.empty()) {
                const auto fileIndex = logi::flow::cli::parseInt(fileIndexValue);
                if (!fileIndex || *fileIndex < 0 || !fileClipboardActive || !clipboardState.remoteFilePending ||
                    static_cast<std::size_t>(*fileIndex) >= clipboardState.remoteFiles.size())
                    return Bytes("error clipboard file is not ready\n");
                const auto& file = clipboardState.remoteFiles[static_cast<std::size_t>(*fileIndex)];
                const auto fileSize = static_cast<std::uint64_t>(file.data.size());
                if (static_cast<std::uint64_t>(*offset) > fileSize ||
                    static_cast<std::uint64_t>(*length) > fileSize - static_cast<std::uint64_t>(*offset))
                    return Bytes("error clipboard file chunk is out of range\n");
                const Bytes chunk =
                    file.data.substr(static_cast<std::size_t>(*offset), static_cast<std::size_t>(*length));
                out << "clipboard stage=ui-file-chunk fileIndex=" << *fileIndex << " offset=" << *offset
                    << " bytes=" << chunk.size() << '\n';
                r << "ok clipboard pending=1 type=file-chunk clipboardId=" << clipboardState.remoteFileClipboardId
                  << " fileIndex=" << *fileIndex << " offset=" << *offset << " totalSize=" << fileSize
                  << " hex=" << bytesToHex(chunk) << "\n";
                return r.str();
            }

            if (!clipboardState.remotePending)
                return Bytes("error clipboard text is not ready\n");
            const auto totalSize = static_cast<std::uint64_t>(clipboardState.remoteData.size());
            if (static_cast<std::uint64_t>(*offset) > totalSize ||
                static_cast<std::uint64_t>(*length) > totalSize - static_cast<std::uint64_t>(*offset))
                return Bytes("error clipboard text chunk is out of range\n");
            const Bytes chunk =
                clipboardState.remoteData.substr(static_cast<std::size_t>(*offset), static_cast<std::size_t>(*length));
            r << "ok clipboard pending=1 type=text-chunk clipboardId=" << clipboardState.remoteClipboardId
              << " format=" << clipboardState.remoteFormat << " offset=" << *offset << " totalSize=" << totalSize
              << " hex=" << bytesToHex(chunk) << "\n";
            return r.str();
        }

        if (fileClipboardActive) {
            r << "ok clipboard pending=1 type=file clipboardId=" << clipboardState.remoteFileClipboardId
              << " ready=" << (clipboardState.remoteFilePending ? 1 : 0);
            if (clipboardState.remoteFilePending) {
                out << "clipboard stage=ui-file-metadata count=" << clipboardState.remoteFiles.size() << '\n';
                r << " clipboardFileCount=" << clipboardState.remoteFiles.size();
                for (std::size_t i = 0; i < clipboardState.remoteFiles.size(); ++i) {
                    const auto& file = clipboardState.remoteFiles[i];
                    r << " clipboardFile" << i << "NameHex=" << bytesToHex(file.descriptor.fileName) << " clipboardFile"
                      << i << "Size=" << file.data.size();
                }
            }
            r << "\n";
            return r.str();
        }

        r << "ok clipboard pending=" << (clipboardState.remotePending ? 1 : 0);
        if (clipboardState.remotePending) {
            r << " type=text clipboardId=" << clipboardState.remoteClipboardId
              << " format=" << clipboardState.remoteFormat << " totalSize=" << clipboardState.remoteData.size();
        }
        r << "\n";
        return r.str();
    }
    if (std::ranges::find(tokens.begin() + 1, tokens.end(), "ack") != tokens.end()) {
        const std::string clipboardId = logi::flow::cli::tokenValue(tokens, "clipboardId");
        if (clipboardId.empty())
            return Bytes("error clipboard ack requires clipboardId\n");
        if (clipboardState.remotePending && clipboardState.remoteClipboardId == clipboardId) {
            clipboardState.clearRemotePending();
            return Bytes("ok clipboard acknowledged\n");
        }
        if (!clipboardState.remoteFileClipboardId.empty() && clipboardState.remoteFileClipboardId == clipboardId &&
            clipboardState.remoteFilePending) {
            out << "clipboard stage=ui-ack type=file count=" << clipboardState.remoteFiles.size() << '\n';
            clearRemoteClipboardFiles(clipboardState);
            return Bytes("ok clipboard acknowledged\n");
        }
        return Bytes("error clipboard id is not ready to acknowledge\n");
    }

    const std::string formatVal = logi::flow::cli::tokenValue(tokens, "format");
    if (formatVal == "file")
        return ControlAction::AdvertiseClipboardFiles;
    return ControlAction::AdvertiseClipboardText;
}

}
