#pragma once

#include "logi/flow/cli/CliTypes.hpp"

#include <cstdint>
#include <string>

namespace logi::flow::cli {

struct ClipboardSyncState {
    std::string localClipboardId;
    std::string localFormat = "text/plain";
    Bytes localData;

    std::string lastRequestedRemoteClipboardId;
    std::string lastRequestedRemoteRequestId;
    bool remotePending = false;
    std::string remoteClipboardId;
    std::string remoteRequestId;
    std::string remoteFormat;
    Bytes remoteData;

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
