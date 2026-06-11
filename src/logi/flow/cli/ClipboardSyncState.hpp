#pragma once

#include "logi/flow/cli/CliTypes.hpp"

#include <cstdint>
#include <string>

namespace logi::flow::cli {

struct ClipboardSyncState {
    std::uint32_t nextLocalSequenceId = 1;
    std::uint32_t localSequenceId = 0;
    std::string localFormat = "text/plain";
    Bytes localData;

    std::uint32_t lastRequestedRemoteSequenceId = 0;
    bool remotePending = false;
    std::uint32_t remoteSequenceId = 0;
    std::string remoteFormat;
    Bytes remoteData;

    [[nodiscard]] std::uint32_t allocateLocalSequenceId() {
        if (nextLocalSequenceId == 0)
            nextLocalSequenceId = 1;
        return nextLocalSequenceId++;
    }

    void rememberLocal(std::uint32_t sequenceId, std::string format, Bytes data) {
        localSequenceId = sequenceId;
        if (sequenceId >= nextLocalSequenceId)
            nextLocalSequenceId = sequenceId + 1;
        localFormat = std::move(format);
        localData = std::move(data);
    }

    void rememberRemote(std::uint32_t sequenceId, std::string format, Bytes data) {
        remotePending = true;
        remoteSequenceId = sequenceId;
        remoteFormat = std::move(format);
        remoteData = std::move(data);
    }

    void clearRemotePending() {
        remotePending = false;
        remoteSequenceId = 0;
        remoteFormat.clear();
        remoteData.clear();
    }
};

}  // namespace logi::flow::cli
