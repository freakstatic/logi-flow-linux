#include "logi/flow/cli/HidppIo.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/HidppReply.hpp"
#include "logi/flow/cli/SocketUtil.hpp"

#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>

namespace logi::flow::cli {

std::string HidppIoResult::diagnostic() const {
    switch (status) {
        case HidppIoStatus::Reply:
            if (response.size() >= 6 && (u8(response[2]) == 0x8f || u8(response[2]) == 0xff))
                return "hidpp-error code=" + std::to_string(u8(response[5]));
            return "reply";
        case HidppIoStatus::NoReply:
            return "no-reply-unconfirmed";
        case HidppIoStatus::WriteFailed:
            return "write-failed errno=" + std::to_string(error);
        case HidppIoStatus::ReadFailed:
            return "read-failed errno=" + std::to_string(error);
    }
    return "unknown";
}

HidppIoResult exchangeHidpp(int fd, std::uint8_t deviceIndex, std::uint8_t featureIndex, std::uint8_t function,
                            const lib::Bytes& params, int timeoutMs) {
    if (fd < 0)
        return {HidppIoStatus::WriteFailed, {}, EBADF};
    std::array<unsigned char, 64> buf{};
    for (int i = 0; i < 16; ++i) {
        if (!fdReadable(fd, 0))
            break;
        ssize_t drained = 0;
        do {
            drained = read(fd, buf.data(), buf.size());
        } while (drained < 0 && errno == EINTR);
        if (drained <= 0)
            break;
    }
    std::array<unsigned char, 20> report{};
    report[0] = 0x11;
    report[1] = deviceIndex;
    report[2] = featureIndex;
    report[3] = (function & 0xf0) | 0x08;
    std::copy_n(params.begin(), std::min(params.size(), report.size() - 4), report.begin() + 4);
    const auto start = Clock::now();
    ssize_t written = -1;
    for (;;) {
        written = write(fd, report.data(), report.size());
        if (written == static_cast<ssize_t>(report.size()))
            break;
        if (written < 0 && errno == EINTR)
            continue;
        if (written < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) && elapsedMs(start) < timeoutMs) {
            const int remaining = std::max(1, timeoutMs - static_cast<int>(elapsedMs(start)));
            if (fdWritable(fd, remaining))
                continue;
            return {HidppIoStatus::WriteFailed, {}, EAGAIN};
        }
        return {HidppIoStatus::WriteFailed, {}, written < 0 ? errno : 0};
    }
    while (elapsedMs(start) < timeoutMs) {
        const int remaining = std::max(1, timeoutMs - static_cast<int>(elapsedMs(start)));
        if (!fdReadable(fd, remaining))
            break;
        const auto n = read(fd, buf.data(), buf.size());
        if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
            continue;
        if (n <= 0)
            return {HidppIoStatus::ReadFailed, {}, n < 0 ? errno : 0};
        lib::Bytes response(reinterpret_cast<const char*>(buf.data()), static_cast<std::size_t>(n));
        if (matchesHidppReply(response, deviceIndex, featureIndex, report[3]))
            return {HidppIoStatus::Reply, std::move(response)};
    }
    return {};
}

bool setHidppCurrentHost(int fd, std::uint8_t deviceIndex, std::uint8_t featureIndex, std::uint8_t hostIndex,
                         int timeoutMs, lib::Bytes* response, std::string* diagnostic) {
    const auto io =
        exchangeHidpp(fd, deviceIndex, featureIndex, 0x10, lib::Bytes(1, static_cast<char>(hostIndex)), timeoutMs);
    const auto& reply = io.response;
    if (response)
        *response = reply;
    if (diagnostic)
        *diagnostic = io.diagnostic();
    // A successful departure can remove the HID endpoint before it replies.
    if (io.status == HidppIoStatus::NoReply)
        return true;
    if (io.status != HidppIoStatus::Reply)
        return false;
    if (reply.size() >= 4 && (u8(reply[2]) == 0x8f || u8(reply[2]) == 0xff))
        return false;
    return reply.size() >= 4 && u8(reply[0]) == 0x11 && u8(reply[2]) == featureIndex && (u8(reply[3]) & 0xf0) == 0x10;
}

}  // namespace logi::flow::cli
