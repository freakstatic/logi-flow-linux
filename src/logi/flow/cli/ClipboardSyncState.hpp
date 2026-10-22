#pragma once

#include "logi/flow/cli/CliTypes.hpp"
#include "logi/flow/cli/ClipboardTaskWorker.hpp"
#include "logi/flow/lib/ClipboardInflate.hpp"
#include "logi/flow/lib/FlowProtocol.hpp"

#include <cstdint>
#include <chrono>
#include <memory>
#include <map>
#include <string>
#include <vector>

namespace logi::flow::cli {

struct ClipboardSyncState {
    struct RemoteFileTransfer {
        logi::flow::lib::FileDescriptor descriptor;
        std::string requestId;
        std::uint64_t totalSize = 0;
        Bytes data;
        std::map<std::uint64_t, std::uint64_t> receivedRanges;
        bool initialized = false;
        bool complete = false;
        std::uint64_t requestedOffset = 0;
        std::uint32_t requestedCount = 0;
    };

    std::string localClipboardId;
    std::string localFormat = "text/plain";
    Bytes localData;

    std::string lastRequestedRemoteClipboardId;
    std::string lastRequestedRemoteRequestId;
    std::string requestedRemoteFormat;
    std::string requestedRemoteHost;
    std::chrono::steady_clock::time_point requestDeadline{};
    unsigned requestAttempts = 0;
    bool requestActive = false;
    bool clipboardSessionFailed = false;
    std::shared_ptr<ClipboardTaskWorker> fileWorker;
    bool remotePending = false;
    std::string remoteClipboardId;
    std::string remoteRequestId;
    std::string remoteFormat;
    Bytes remoteData;

    // File clipboard state (remote → local)
    std::vector<logi::flow::lib::FileDescriptor> remoteFileDescriptors;
    std::string remoteFileClipboardId;
    std::string remoteFileRequestId;
    std::vector<RemoteFileTransfer> remoteFiles;
    bool remoteFilePending = false;

    // File clipboard state (local → remote)
    // When the local user copies a file, we store its path here so we
    // can reply to GetFileDescriptorsPacket / GetFileDataPacket.
    std::vector<logi::flow::lib::FileDescriptor> localFileDescriptors;
    std::string localFileClipboardId;

    void rememberLocal(std::string clipboardId, std::string format, Bytes data) {
        localClipboardId = std::move(clipboardId);
        localFormat = std::move(format);
        localData = std::move(data);
    }

    void rememberRemote(std::string clipboardId, std::string requestId, std::string format, Bytes data) {
        remotePending = true;
        remoteClipboardId = std::move(clipboardId);
        remoteRequestId = std::move(requestId);
        remoteFormat = std::move(format);
        // parseFormatDataPayloadResult() validates and inflates text before
        // it reaches this state. Do not guess based on a byte prefix here:
        // valid clipboard text can coincidentally begin with zlib magic.
        remoteData = std::move(data);
    }

    void clearRemotePending() {
        remotePending = false;
        remoteClipboardId.clear();
        remoteRequestId.clear();
        remoteFormat.clear();
        remoteData.clear();
    }
};

}  // namespace logi::flow::cli
