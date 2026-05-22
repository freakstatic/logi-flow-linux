#pragma once

#include "logi/flow/lib/MarconiCrypto.hpp"

#include <unistd.h>

#include <cstdint>
#include <iosfwd>
#include <netinet/in.h>
#include <set>
#include <string>
#include <utility>

namespace logi::flow::cli {

using logi::flow::lib::Bytes;

class UniqueFd {
public:
    constexpr UniqueFd() noexcept = default;
    explicit constexpr UniqueFd(int fd) noexcept : fd_(fd) {}
    ~UniqueFd() { reset(); }

    UniqueFd(const UniqueFd&) = delete;
    UniqueFd& operator=(const UniqueFd&) = delete;

    constexpr UniqueFd(UniqueFd&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
    UniqueFd& operator=(UniqueFd&& other) noexcept {
        if (this != &other)
            reset(std::exchange(other.fd_, -1));
        return *this;
    }

    [[nodiscard]] constexpr int get() const noexcept { return fd_; }
    [[nodiscard]] constexpr bool valid() const noexcept { return fd_ >= 0; }
    [[nodiscard]] explicit constexpr operator bool() const noexcept { return valid(); }

    [[nodiscard]] constexpr int release() noexcept { return std::exchange(fd_, -1); }

    void reset(int fd = -1) noexcept {
        if (fd_ >= 0)
            ::close(fd_);
        fd_ = fd;
    }

private:
    int fd_ = -1;
};

struct UdpDatagram {
    Bytes data;
    std::string senderAddress;
    std::uint16_t senderPort = 0;
};

[[nodiscard]] bool parseIp(const std::string& ip, in_addr* out);
[[nodiscard]] bool isAnyAddress(const std::string& ip) noexcept;
[[nodiscard]] std::string sockaddrToIp(const sockaddr_in& addr);
[[nodiscard]] std::set<std::string> localIpv4Addresses(bool includeLoopback = false);
[[nodiscard]] std::string defaultIpv4BroadcastAddress(const std::string& bindAddress);
[[nodiscard]] bool validIpOrAny(const std::string& ip);
void setNonblock(int fd, bool on = true);
[[nodiscard]] int createUdpBind(const std::string& bindAddress, std::uint16_t port, std::ostream& err,
                                const std::string& label, bool warnOnly = false);
[[nodiscard]] int createTcpServer(const std::string& bindAddress, std::uint16_t port, std::ostream& err,
                                  const std::string& label);
[[nodiscard]] bool writeUdpDatagram(const Bytes& frame, const std::string& address, std::uint16_t port);
[[nodiscard]] bool recvUdpDatagram(int fd, UdpDatagram* d);
[[nodiscard]] bool fdReadable(int fd, int timeoutMs);
[[nodiscard]] bool fdWritable(int fd, int timeoutMs);
[[nodiscard]] bool writeAll(int fd, const Bytes& data, int timeoutMs = 1000);
[[nodiscard]] int acceptPending(int fd, std::string* ip = nullptr, std::uint16_t* port = nullptr);
[[nodiscard]] int connectTcp(const std::string& host, std::uint16_t port, int timeoutMs, std::ostream& err);

}  // namespace logi::flow::cli
