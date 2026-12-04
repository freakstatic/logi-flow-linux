#include "logi/flow/cli/HidppIo.hpp"
#include "logi/flow/cli/SocketUtil.hpp"

#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <future>
#include <iostream>
#include <stdexcept>

namespace cli = logi::flow::cli;
using cli::Bytes;

void require(bool value, const char* message) {
    if (!value)
        throw std::runtime_error(message);
}

std::array<cli::UniqueFd, 2> sockets() {
    int fds[2];
    require(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, fds) == 0, "socketpair failed");
    return {cli::UniqueFd(fds[0]), cli::UniqueFd(fds[1])};
}

int main() {
    try {
        for (const std::size_t length : {0u, 1u, 3u, 16u, 32u}) {
            Bytes params(length, '\0');
            for (std::size_t i = 1; i < params.size(); ++i)
                params[i] = static_cast<char>(0x80u + i);
            auto pair = sockets();
            auto device = std::async(std::launch::async, [&] {
                require(cli::fdReadable(pair[1].get(), 1000), "binary fixture command not sent");
                std::array<char, 20> report{};
                require(read(pair[1].get(), report.data(), report.size()) == 20,
                        "binary fixture report length changed");
                require(Bytes(report.data(), 4) == Bytes("\x11\xff\x09\x18", 4), "binary fixture header changed");
                for (std::size_t i = 4; i < report.size(); ++i)
                    require(report[i] == (i - 4 < params.size() ? params[i - 4] : '\0'),
                            "binary payload was not copied/truncated/padded exactly");
            });
            const auto result = cli::exchangeHidpp(pair[0].get(), 255, 9, 0x10, params, 10);
            device.get();
            require(result.status == cli::HidppIoStatus::NoReply, "binary fixture implied a device acknowledgement");
        }
        for (const auto& response : {Bytes("\x11\xff\x09\x18", 4), Bytes("\x11\xff\xff\x09\x18\x01", 6)}) {
            auto pair = sockets();
            auto device = std::async(std::launch::async, [&] {
                for (int attempt = 0; attempt < 2; ++attempt) {
                    require(cli::fdReadable(pair[1].get(), 1000), "command not sent");
                    std::array<char, 20> report{};
                    require(read(pair[1].get(), report.data(), report.size()) == 20, "wrong report length");
                    require(Bytes(report.data(), 5) == Bytes("\x11\xff\x09\x18\x01", 5), "wire command changed");
                    const Bytes notification("\x11\xff\x09\x10", 4);
                    const Bytes otherDevice("\x11\x01\x09\x18", 4);
                    require(write(pair[1].get(), notification.data(), notification.size()) == 4, "notification failed");
                    require(write(pair[1].get(), otherDevice.data(), otherDevice.size()) == 4,
                            "unrelated reply failed");
                    require(
                        write(pair[1].get(), response.data(), response.size()) == static_cast<ssize_t>(response.size()),
                        "reply failed");
                }
            });
            const auto result = cli::exchangeHidpp(pair[0].get(), 255, 9, 0x10, Bytes(1, '\x01'), 1000);
            Bytes hostReply;
            std::string diagnostic;
            const auto accepted = cli::setHidppCurrentHost(pair[0].get(), 255, 9, 1, 1000, &hostReply, &diagnostic);
            device.get();
            require(result.status == cli::HidppIoStatus::Reply && result.response == response,
                    "command reply/error lost or unrelated event accepted");
            require(result.diagnostic() == (response.size() == 6 ? "hidpp-error code=1" : "reply"),
                    "HID++ error not distinguished from successful reply");
            require(accepted == (response.size() == 4) && hostReply == response && diagnostic == result.diagnostic(),
                    "ChangeHost command accepted a HID++ error or lost the diagnostic");
        }
        auto pair = sockets();
        const auto unconfirmed = cli::exchangeHidpp(pair[0].get(), 255, 9, 0x10, Bytes(1, '\x01'), 10);
        require(unconfirmed.status == cli::HidppIoStatus::NoReply && unconfirmed.response.empty() &&
                    unconfirmed.diagnostic() == "no-reply-unconfirmed",
                "timeout reported as a reply");
        Bytes hostReply;
        std::string diagnostic;
        require(cli::setHidppCurrentHost(pair[0].get(), 255, 9, 1, 10, &hostReply, &diagnostic) && hostReply.empty() &&
                    diagnostic == "no-reply-unconfirmed",
                "no-reply departure compatibility changed or implied a confirmed switch");
        const auto failed = cli::exchangeHidpp(-1, 255, 9, 0x10, {}, 10);
        require(failed.status == cli::HidppIoStatus::WriteFailed && failed.error == EBADF &&
                    failed.diagnostic().starts_with("write-failed"),
                "invalid fd reported as a timeout");
        cli::UniqueFd readOnly(open("/dev/null", O_RDONLY | O_CLOEXEC));
        require(readOnly.get() >= 0, "cannot open null fixture");
        const auto writeFailed = cli::exchangeHidpp(readOnly.get(), 255, 9, 0x10, {}, 10);
        require(writeFailed.status == cli::HidppIoStatus::WriteFailed && writeFailed.error == EBADF,
                "write failure reported as an unconfirmed switch");
        require(!cli::setHidppCurrentHost(readOnly.get(), 255, 9, 1, 10, &hostReply, &diagnostic) &&
                    diagnostic.starts_with("write-failed"),
                "ChangeHost accepted an unsuccessful write");
        auto closed = sockets();
        auto device = std::async(std::launch::async, [&] {
            require(cli::fdReadable(closed[1].get(), 1000), "disconnect fixture command not sent");
            std::array<char, 20> report{};
            require(read(closed[1].get(), report.data(), report.size()) == 20, "disconnect fixture read failed");
            closed[1].reset();
        });
        const auto disconnected = cli::exchangeHidpp(closed[0].get(), 255, 9, 0x10, {}, 1000);
        device.get();
        require(disconnected.status == cli::HidppIoStatus::ReadFailed && disconnected.response.empty(),
                "disconnect reported as a reply");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
