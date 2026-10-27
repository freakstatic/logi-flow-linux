#pragma once

#include "logi/flow/lib/MarconiCrypto.hpp"

#include <string>

namespace logi::flow::cli {

enum class HidppIoStatus {
    Reply,
    NoReply,
    WriteFailed,
    ReadFailed
};

struct HidppIoResult {
    HidppIoStatus status = HidppIoStatus::NoReply;
    lib::Bytes response;
    int error = 0;

    std::string diagnostic() const;
};

HidppIoResult exchangeHidpp(int fd, std::uint8_t deviceIndex, std::uint8_t featureIndex, std::uint8_t function,
                            const lib::Bytes& params, int timeoutMs);

bool setHidppCurrentHost(int fd, std::uint8_t deviceIndex, std::uint8_t featureIndex, std::uint8_t hostIndex,
                         int timeoutMs, lib::Bytes* response, std::string* diagnostic = nullptr);

}  // namespace logi::flow::cli
