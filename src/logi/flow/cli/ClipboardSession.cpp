#include "logi/flow/cli/ClipboardSession.hpp"

#include "logi/flow/cli/CliClipboard.hpp"
#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/lib/FlowProtocol.hpp"

#include <algorithm>
#include <cstring>
#include <vector>

namespace logi::flow::cli {

namespace {

bool storeFileChunk(ClipboardSyncState::RemoteFileTransfer& transfer,
                    const logi::flow::lib::FileDataPayload& payload, std::string* error) {
    if (payload.totalSize > logi::flow::lib::kMaxClipboardFileSize || payload.offset > payload.totalSize ||
        payload.data.size() > payload.totalSize - payload.offset) {
        if (error)
            *error = "file chunk exceeds declared size";
        return false;
    }
    if (payload.totalSize != transfer.descriptor.fileSize) {
        if (error)
            *error = "file data size differs from advertised descriptor";
        return false;
    }
    if (!transfer.initialized) {
        transfer.totalSize = payload.totalSize;
        transfer.data.resize(static_cast<std::size_t>(payload.totalSize));
        transfer.initialized = true;
    } else if (transfer.totalSize != payload.totalSize) {
        if (error)
            *error = "file data total size changed during transfer";
        return false;
    }

    if (!payload.data.empty()) {
        std::memcpy(transfer.data.data() + payload.offset, payload.data.data(), payload.data.size());
        std::uint64_t begin = payload.offset;
        std::uint64_t end = begin + payload.data.size();
        auto it = transfer.receivedRanges.lower_bound(begin);
        if (it != transfer.receivedRanges.begin()) {
            auto previous = std::prev(it);
            if (previous->second >= begin)
                it = previous;
        }
        while (it != transfer.receivedRanges.end() && it->first <= end) {
            if (it->second < begin) {
                ++it;
                continue;
            }
            begin = std::min(begin, it->first);
            end = std::max(end, it->second);
            it = transfer.receivedRanges.erase(it);
        }
        transfer.receivedRanges.emplace(begin, end);
    }
    transfer.complete = transfer.totalSize == 0 ||
                        (transfer.receivedRanges.size() == 1 && transfer.receivedRanges.begin()->first == 0 &&
                         transfer.receivedRanges.begin()->second == transfer.totalSize);
    return true;
}

}  // namespace

bool handleClipboardPacket(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                           const std::string& localHostName, ClipboardSyncState& clipboardState,
                           const std::string& innerClass, const Bytes& innerPayload, std::ostream& out,
                           std::ostream& err, const char* logPrefix) {
    const auto kind = logi::flow::lib::classifyClipboardPacket(innerClass);
    if (kind == logi::flow::lib::ClipboardPacketKind::Unknown)
        return false;

    auto requestClipboardDataFromPeer = [&](const std::string& clipboardId, const std::string& formatName) {
        std::string msg;
        const Bytes reply = sendClipboardGetFormatDataFrame(sock, sessionKeyId, sessionKey, localHostName, clipboardId,
                                                            formatName, &msg);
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
            if (!logi::flow::lib::parseClipboardUpdatePayload(innerPayload, &hostName, &clipboardId, &formats)) {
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
            if (clipboardState.lastRequestedRemoteClipboardId != clipboardId) {
                clipboardState.remotePending = false;
                clipboardState.remoteData.clear();
                clipboardState.remoteFilePending = false;
                clipboardState.remoteFileDescriptors.clear();
                clipboardState.remoteFiles.clear();
                clipboardState.remoteFileClipboardId.clear();
                if (preferredFormat.value() == "file") {
                    // File clipboard: request file descriptors first
                    std::string msg;
                    const Bytes reply =
                        sendGetFileDescriptorsFrame(sock, sessionKeyId, sessionKey, localHostName, clipboardId, &msg);
                    if (startsWith(reply, "ok")) {
                        clipboardState.lastRequestedRemoteClipboardId = clipboardId;
                        out << logPrefix << " " << msg << "\n";
                    } else {
                        err << logPrefix << " " << trim(std::string(reply.begin(), reply.end())) << "\n";
                    }
                } else {
                    requestClipboardDataFromPeer(clipboardId, preferredFormat.value());
                }
            }
            break;
        }
        case logi::flow::lib::ClipboardPacketKind::GetFormatData: {
            std::string hostName, clipboardId, requestId, formatName;
            if (!logi::flow::lib::parseGetFormatDataPayload(innerPayload, &hostName, &clipboardId, &requestId,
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
            auto fmtResult = logi::flow::lib::parseFormatDataPayloadResult(innerPayload);
            if (!fmtResult) {
                err << "failed to parse " << logPrefix << " FormatDataPacket: " << fmtResult.error().message() << "\n";
                break;
            }
            const auto& fmtParsed = fmtResult.value();
            hostName = fmtParsed.hostName;
            clipboardId = fmtParsed.clipboardId;
            requestId = fmtParsed.requestId;
            formatName = fmtParsed.formatName;
            data = fmtParsed.data;
            clipboardState.rememberRemote(clipboardId, requestId, formatName, data);
            out << logPrefix << " clipboard data host=" << hostName << " clipboardId=" << clipboardId
                << " requestId=" << requestId << " format=" << formatName << " bytes=" << data.size() << "\n";
            break;
        }
        case logi::flow::lib::ClipboardPacketKind::FileDescriptors: {
            auto result = logi::flow::lib::parseFileDescriptorsPayloadResult(innerPayload);
            if (!result) {
                err << "failed to parse " << logPrefix << " FileDescriptorsPacket: " << result.error().message()
                    << "\n";
                break;
            }
            const auto& parsed = result.value();
            if (parsed.clipboardId != clipboardState.lastRequestedRemoteClipboardId) {
                err << "ignored FileDescriptorsPacket for an unrequested clipboard id\n";
                break;
            }
            out << logPrefix << " file descriptors host=" << parsed.hostName << " clipboardId=" << parsed.clipboardId
                << " requestId=" << parsed.requestId << " count=" << parsed.descriptors.size() << "\n";
            for (const auto& desc : parsed.descriptors) {
                out << "  file: " << desc.fileName << " size=" << desc.fileSize << " attrs=0x" << std::hex
                    << desc.attributes << std::dec << " filePath=" << desc.filePath << "\n";
            }
            // Store the file descriptors
            clipboardState.remoteFileDescriptors = parsed.descriptors;
            clipboardState.remoteFileClipboardId = parsed.clipboardId;
            clipboardState.remoteFileRequestId = parsed.requestId;
            clipboardState.remoteFiles.clear();
            clipboardState.remoteFiles.reserve(parsed.descriptors.size());
            for (const auto& desc : parsed.descriptors) {
                if (desc.flags != 0) {
                    err << logPrefix << " skipping unsupported directory entry: " << desc.fileName << "\n";
                    continue;
                }
                ClipboardSyncState::RemoteFileTransfer transfer;
                transfer.descriptor = desc;
                clipboardState.remoteFiles.push_back(std::move(transfer));
            }
            clipboardState.remoteFilePending = clipboardState.remoteFiles.empty();
            // Request file data for each descriptor
            for (auto& transfer : clipboardState.remoteFiles) {
                std::string msg;
                const Bytes reply = sendGetFileDataFrame(sock, sessionKeyId, sessionKey, localHostName,
                                                         parsed.clipboardId, transfer.descriptor.filePath,
                                                         transfer.descriptor, &msg, &transfer.requestId);
                if (startsWith(reply, "ok"))
                    out << logPrefix << " " << msg << " filePath=" << transfer.descriptor.filePath << "\n";
                else
                    err << logPrefix << " " << trim(std::string(reply.begin(), reply.end())) << "\n";
            }
            break;
        }
        case logi::flow::lib::ClipboardPacketKind::GetFileDescriptors: {
            auto result = logi::flow::lib::parseGetFileDescriptorsPayloadResult(innerPayload);
            if (!result) {
                err << "failed to parse " << logPrefix << " GetFileDescriptorsPacket: " << result.error().message()
                    << "\n";
                break;
            }
            const auto& parsed = result.value();
            out << logPrefix << " get file descriptors host=" << parsed.hostName
                << " clipboardId=" << parsed.clipboardId << " requestId=" << parsed.requestId << "\n";
            if (parsed.clipboardId != clipboardState.localFileClipboardId) {
                err << logPrefix << " ignored file descriptor request for an unadvertised clipboard id\n";
                break;
            }
            // Reply with our local file descriptors
            if (!clipboardState.localFileDescriptors.empty()) {
                std::string msg;
                const Bytes reply =
                    sendFileDescriptorsReply(sock, sessionKeyId, sessionKey, localHostName, clipboardState,
                                             parsed.clipboardId, parsed.requestId, &msg);
                if (startsWith(reply, "ok"))
                    out << logPrefix << " " << msg << "\n";
                else
                    err << logPrefix << " " << trim(std::string(reply.begin(), reply.end())) << "\n";
            } else {
                out << logPrefix << " no local file descriptors to send\n";
            }
            break;
        }
        case logi::flow::lib::ClipboardPacketKind::GetFileData: {
            auto result = logi::flow::lib::parseGetFileDataPayloadResult(innerPayload);
            if (!result) {
                err << "failed to parse " << logPrefix << " GetFileDataPacket: " << result.error().message() << "\n";
                break;
            }
            const auto& parsed = result.value();
            out << logPrefix << " get file data host=" << parsed.hostName << " clipboardId=" << parsed.clipboardId
                << " requestId=" << parsed.requestId << " file=" << parsed.descriptor.fileName << "\n";
            if (parsed.clipboardId != clipboardState.localFileClipboardId) {
                err << logPrefix << " ignored file data request for an unadvertised clipboard id\n";
                break;
            }
            const auto localFile = std::find_if(
                clipboardState.localFileDescriptors.begin(), clipboardState.localFileDescriptors.end(),
                [&parsed](const auto& desc) {
                    return desc.filePath == parsed.filePath && desc.fileName == parsed.descriptor.fileName &&
                           desc.fileSize == parsed.descriptor.fileSize;
                });
            if (localFile == clipboardState.localFileDescriptors.end()) {
                err << logPrefix << " ignored request for a file that was not advertised\n";
                break;
            }
            // Use the source path retained when the file was advertised, not
            // the peer-supplied path from GetFileDataPacket.
            std::string msg;
            const Bytes reply = sendFileDataReply(sock, sessionKeyId, sessionKey, localHostName,
                                                  parsed.clipboardId, parsed.requestId, localFile->filePath,
                                                  *localFile, &msg, parsed.offset);
            if (startsWith(reply, "ok"))
                out << logPrefix << " " << msg << "\n";
            else
                err << logPrefix << " " << trim(std::string(reply.begin(), reply.end())) << "\n";
            break;
        }
        case logi::flow::lib::ClipboardPacketKind::FileData: {
            auto result = logi::flow::lib::parseFileDataPayloadResult(innerPayload);
            if (!result) {
                err << "failed to parse " << logPrefix << " FileDataPacket: " << result.error().message() << "\n";
                break;
            }
            const auto& parsed = result.value();
            if (parsed.clipboardId != clipboardState.remoteFileClipboardId) {
                err << logPrefix << " ignored file data for an unexpected clipboard id\n";
                break;
            }
            const auto transfer = std::find_if(
                clipboardState.remoteFiles.begin(), clipboardState.remoteFiles.end(),
                [&parsed](const auto& file) { return file.descriptor.filePath == parsed.filePath; });
            if (transfer == clipboardState.remoteFiles.end() || transfer->requestId != parsed.requestId) {
                err << logPrefix << " ignored unsolicited file data packet\n";
                break;
            }
            std::string chunkError;
            if (!storeFileChunk(*transfer, parsed, &chunkError)) {
                err << logPrefix << " rejected file data: " << chunkError << "\n";
                break;
            }
            out << logPrefix << " file data host=" << parsed.hostName << " clipboardId=" << parsed.clipboardId
                << " requestId=" << parsed.requestId << " file=" << parsed.descriptor.fileName
                << " size=" << parsed.totalSize << " data=" << parsed.data.size() << " bytes\n";
            clipboardState.remoteFilePending = std::all_of(
                clipboardState.remoteFiles.begin(), clipboardState.remoteFiles.end(),
                [](const auto& file) { return file.complete; });
            break;
        }
        case logi::flow::lib::ClipboardPacketKind::Error: {
            auto result = logi::flow::lib::parseErrorPayloadResult(innerPayload);
            if (!result) {
                err << "failed to parse " << logPrefix << " ErrorPacket: " << result.error().message() << "\n";
                break;
            }
            const auto& parsed = result.value();
            out << logPrefix << " error host=" << parsed.hostName << " clipboardId=" << parsed.clipboardId
                << " requestId=" << parsed.requestId << " message=" << parsed.message << "\n";
            break;
        }
        case logi::flow::lib::ClipboardPacketKind::GetFolderFileDescriptors:
            err << logPrefix << " folder clipboard transfers are not supported\n";
            break;
        default:
            break;
    }

    return true;
}

}  // namespace logi::flow::cli
