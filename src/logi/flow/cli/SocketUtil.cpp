#include "logi/flow/cli/SocketUtil.hpp"

#include "logi/flow/cli/CliCommon.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <iostream>
#include <memory>
#include <poll.h>
#include <stdexcept>
#include <system_error>
#include <unordered_map>

namespace logi::flow::cli {

namespace {
thread_local std::unordered_map<int, AsyncSessionWriter*> sessionWriters;
constexpr int sendFlags = MSG_DONTWAIT | MSG_NOSIGNAL;
}  // namespace

AsyncSessionWriter::AsyncSessionWriter(int fd) : AsyncSessionWriter(fd, Limits{}) {
}

AsyncSessionWriter::AsyncSessionWriter(int fd, Limits limits) : _fd(fd), _limits(limits) {
    if (fd < 0 || limits.maxQueuedBytes == 0 || limits.frameTimeout.count() <= 0 || limits.maxFlushBytes == 0 ||
        limits.maxFlushTime.count() <= 0)
        throw std::invalid_argument("invalid session writer descriptor or limits");
    if (!sessionWriters.emplace(fd, this).second)
        throw std::logic_error("session writer already registered for descriptor");
}

AsyncSessionWriter::~AsyncSessionWriter() {
    sessionWriters.erase(_fd);
    // Abandoning a queued (possibly partially transmitted) frame must never
    // allow subsequent direct writes to continue the corrupted stream.
    if (pending())
        fail();
}

bool AsyncSessionWriter::fail() noexcept {
    _failed = true;
    shutdown(_fd, SHUT_RDWR);
    _frames.clear();
    _queued_bytes = 0;
    _offset = 0;
    return false;
}

bool AsyncSessionWriter::enqueue(const Bytes& data) {
    if (_failed)
        return false;
    const auto now = Clock::now();
    if ((!_frames.empty() && now >= _frames.front().deadline) || data.size() > _limits.maxQueuedBytes - _queued_bytes)
        return fail();
    if (data.empty())
        return true;
    try {
        _frames.push_back({data, now + _limits.frameTimeout});
    } catch (const std::bad_alloc&) {
        return fail();
    }
    _queued_bytes += data.size();
    // Small control/handshake writes retain immediate error reporting. Larger
    // frames get only the same bounded nonblocking flush as an event-loop tick.
    return !_limits.flushOnEnqueue || flush();
}

bool AsyncSessionWriter::flush() {
    if (_failed)
        return false;
    const auto end = Clock::now() + _limits.maxFlushTime;
    std::size_t sent = 0;
    while (!_frames.empty()) {
        const auto now = Clock::now();
        auto& frame = _frames.front();
        if (now >= frame.deadline)
            return fail();
        if (sent >= _limits.maxFlushBytes || now >= end)
            break;
        const auto count = std::min(frame.bytes.size() - _offset, _limits.maxFlushBytes - sent);
        const auto n = send(_fd, frame.bytes.data() + _offset, count, sendFlags);
        if (n < 0 && errno == EINTR)
            continue;  // Time and frame deadline are checked on every retry.
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            break;
        if (n <= 0)
            return fail();
        _offset += static_cast<std::size_t>(n);
        sent += static_cast<std::size_t>(n);
        if (_offset == frame.bytes.size()) {
            _queued_bytes -= frame.bytes.size();
            _frames.pop_front();
            _offset = 0;
        }
    }
    return true;
}

bool parseIp(const std::string& ip, in_addr* out) {
    return out && ip.find('\0') == std::string::npos && inet_pton(AF_INET, ip.c_str(), out) == 1;
}

bool isAnyAddress(const std::string& ip) noexcept {
    return ip.empty() || ip == "0.0.0.0" || ip == "::";
}

std::string sockaddrToIp(const sockaddr_in& addr) {
    std::array<char, INET_ADDRSTRLEN> buffer{};
    if (!inet_ntop(AF_INET, &addr.sin_addr, buffer.data(), buffer.size()))
        return {};
    return buffer.data();
}

std::set<std::string> localIpv4Addresses(bool includeLoopback) {
    std::set<std::string> ips;
    ifaddrs* ifaddr = nullptr;
    if (getifaddrs(&ifaddr) != 0)
        return ips;
    std::unique_ptr<ifaddrs, decltype(&freeifaddrs)> ifaddrsGuard(ifaddr, freeifaddrs);
    for (auto* ifa = ifaddr; ifa; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET)
            continue;
        if (!includeLoopback && (ifa->ifa_flags & IFF_LOOPBACK))
            continue;
        ips.insert(sockaddrToIp(*reinterpret_cast<sockaddr_in*>(ifa->ifa_addr)));
    }
    return ips;
}

std::string defaultIpv4BroadcastAddress(const std::string& bindAddress) {
    if (!isAnyAddress(bindAddress)) {
        const auto dot = bindAddress.rfind('.');
        if (dot != std::string::npos)
            return bindAddress.substr(0, dot + 1) + "255";
    }

    std::string selected;
    ifaddrs* ifaddr = nullptr;
    if (getifaddrs(&ifaddr) == 0) {
        std::unique_ptr<ifaddrs, decltype(&freeifaddrs)> ifaddrsGuard(ifaddr, freeifaddrs);
        for (auto* ifa = ifaddr; ifa; ifa = ifa->ifa_next) {
            if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET)
                continue;
            if (!(ifa->ifa_flags & IFF_UP))
                continue;
            if (ifa->ifa_flags & IFF_LOOPBACK)
                continue;
            if (!(ifa->ifa_flags & IFF_BROADCAST) || !ifa->ifa_broadaddr)
                continue;

            auto* broadcast = reinterpret_cast<sockaddr_in*>(ifa->ifa_broadaddr);
            selected = sockaddrToIp(*broadcast);
            if (!selected.empty() && selected != "0.0.0.0")
                break;
        }
    }

    return selected.empty() ? "255.255.255.255" : selected;
}

bool validIpOrAny(const std::string& ip) {
    if (isAnyAddress(ip))
        return true;
    in_addr tmp{};
    return parseIp(ip, &tmp);
}

sockaddr_in makeSockaddr(const std::string& address, std::uint16_t port) {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (isAnyAddress(address)) {
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
    } else if (inet_pton(AF_INET, address.c_str(), &addr.sin_addr) != 1) {
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
    }
    return addr;
}

void setNonblock(int fd, bool on) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0)
        return;
    if (on)
        flags |= O_NONBLOCK;
    else
        flags &= ~O_NONBLOCK;
    fcntl(fd, F_SETFL, flags);
}

int createUdpBind(const std::string& bindAddress, std::uint16_t port, std::ostream& err, const std::string& label,
                  bool warnOnly) {
    UniqueFd fd(socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0));
    if (!fd) {
        const std::error_code error(errno, std::generic_category());
        if (!warnOnly)
            err << "socket failed for " << label << ": " << error.message() << "\n";
        return -1;
    }
    int one = 1;
    setsockopt(fd.get(), SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    setsockopt(fd.get(), SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    auto addr = makeSockaddr(bindAddress, port);
    if (bind(fd.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        const std::error_code error(errno, std::generic_category());
        if (!warnOnly)
            err << "bind failed for " << label << " " << bindAddress << ":" << port << ": " << error.message() << "\n";
        return -1;
    }
    setNonblock(fd.get());
    return fd.release();
}

int createTcpServer(const std::string& bindAddress, std::uint16_t port, std::ostream& err, const std::string& label) {
    UniqueFd fd(socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
    if (!fd) {
        const std::error_code error(errno, std::generic_category());
        err << "socket failed for " << label << ": " << error.message() << "\n";
        return -1;
    }
    int one = 1;
    setsockopt(fd.get(), SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    auto addr = makeSockaddr(bindAddress, port);
    if (bind(fd.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        const std::error_code error(errno, std::generic_category());
        err << "bind failed for " << label << " " << bindAddress << ":" << port << ": " << error.message() << "\n";
        return -1;
    }
    if (listen(fd.get(), 4) < 0) {
        const std::error_code error(errno, std::generic_category());
        err << "listen failed for " << label << ": " << error.message() << "\n";
        return -1;
    }
    setNonblock(fd.get());
    return fd.release();
}

bool writeUdpDatagram(const Bytes& frame, const std::string& address, std::uint16_t port) {
    UniqueFd fd(socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0));
    if (!fd)
        return false;
    int one = 1;
    setsockopt(fd.get(), SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    auto addr = makeSockaddr(address, port);
    ssize_t n = 0;
    do {
        n = sendto(fd.get(), frame.data(), frame.size(), 0, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    } while (n < 0 && errno == EINTR);
    return n == static_cast<ssize_t>(frame.size());
}

bool recvUdpDatagram(int fd, UdpDatagram* d) {
    std::array<char, 65536> buf;
    sockaddr_in from{};
    socklen_t len = sizeof(from);
    ssize_t n = 0;
    do {
        n = recvfrom(fd, buf.data(), buf.size(), MSG_DONTWAIT, reinterpret_cast<sockaddr*>(&from), &len);
    } while (n < 0 && errno == EINTR);
    if (n <= 0)
        return false;
    if (d) {
        d->data.assign(buf.data(), static_cast<std::size_t>(n));
        d->senderAddress = sockaddrToIp(from);
        d->senderPort = ntohs(from.sin_port);
    }
    return true;
}

bool fdReadable(int fd, int timeoutMs) {
    if (fd < 0)
        return false;
    pollfd pfd{};
    pfd.fd = fd;
    pfd.events = POLLIN;
    const auto deadline = Clock::now() + std::chrono::milliseconds(std::max(0, timeoutMs));
    for (;;) {
        const int wait = timeoutMs <= 0
                             ? timeoutMs
                             : static_cast<int>(std::chrono::ceil<std::chrono::milliseconds>(
                                                    std::max(Clock::duration::zero(), deadline - Clock::now()))
                                                    .count());
        const int rc = poll(&pfd, 1, wait);
        if (rc < 0 && errno == EINTR && (timeoutMs < 0 || Clock::now() < deadline))
            continue;
        return rc > 0 && (pfd.revents & POLLIN) != 0;
    }
}

bool fdWritable(int fd, int timeoutMs) {
    if (fd < 0)
        return false;
    pollfd pfd{};
    pfd.fd = fd;
    pfd.events = POLLOUT;
    const auto deadline = Clock::now() + std::chrono::milliseconds(std::max(0, timeoutMs));
    for (;;) {
        const int wait = timeoutMs <= 0
                             ? timeoutMs
                             : static_cast<int>(std::chrono::ceil<std::chrono::milliseconds>(
                                                    std::max(Clock::duration::zero(), deadline - Clock::now()))
                                                    .count());
        const int rc = poll(&pfd, 1, wait);
        if (rc < 0 && errno == EINTR && (timeoutMs < 0 || Clock::now() < deadline))
            continue;
        return rc > 0 && (pfd.revents & POLLOUT) != 0;
    }
}

bool queueSessionFrame(int fd, const Bytes& data) {
    if (const auto it = sessionWriters.find(fd); it != sessionWriters.end())
        return it->second->queueFrame(data);
    return writeAll(fd, data);
}

namespace {
bool writeSocketBytes(int fd, const Bytes& data, int timeoutMs) {
    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + std::chrono::milliseconds(std::max(0, timeoutMs));
    std::size_t off = 0;
    bool attempted = false;
    while (off < data.size()) {
        // Allow one immediate attempt even for a zero timeout. Every subsequent
        // send/poll/EINTR retry shares the original absolute deadline.
        if (attempted && Clock::now() >= deadline)
            return false;
        attempted = true;
        ssize_t n = send(fd, data.data() + off, data.size() - off, sendFlags);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            const auto remaining = deadline - Clock::now();
            if (remaining <= Clock::duration::zero())
                return false;
            const auto waitMs = std::chrono::ceil<std::chrono::milliseconds>(remaining).count();
            pollfd pfd{fd, POLLOUT, 0};
            const int ready = poll(&pfd, 1, static_cast<int>(waitMs));
            if (ready < 0 && errno == EINTR)
                continue;
            if (ready <= 0 || (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) || !(pfd.revents & POLLOUT))
                return false;
            continue;
        }
        if (n <= 0)
            return false;
        off += static_cast<std::size_t>(n);
    }
    return true;
}
}  // namespace

bool AsyncSessionWriter::sendControlFrame(const Bytes& data, int timeoutMs) {
    if (_failed)
        return false;
    if (data.size() > _limits.maxQueuedBytes)
        return fail();
    // Never interleave a control frame into a partially transmitted bulk frame.
    if (pending() || !_limits.flushOnEnqueue)
        return enqueue(data);
    return writeSocketBytes(_fd, data, timeoutMs) || fail();
}

bool AsyncSessionWriter::queueFrame(const Bytes& data) {
    return enqueue(data);
}

bool writeAll(int fd, const Bytes& data, int timeoutMs) {
    // Compatibility bridge for legacy fd-based helpers. Active session effects
    // and clipboard paths use the explicitly owned transport instead.
    if (const auto it = sessionWriters.find(fd); it != sessionWriters.end())
        return it->second->sendControlFrame(data, timeoutMs);
    return writeSocketBytes(fd, data, timeoutMs);
}

int acceptPending(int fd, std::string* ip, std::uint16_t* port) {
    sockaddr_in addr{};
    socklen_t len = sizeof(addr);
    int c = -1;
    do {
        c = accept4(fd, reinterpret_cast<sockaddr*>(&addr), &len, SOCK_NONBLOCK | SOCK_CLOEXEC);
    } while (c < 0 && errno == EINTR);
    if (c >= 0) {
        if (ip)
            *ip = sockaddrToIp(addr);
        if (port)
            *port = ntohs(addr.sin_port);
    }
    return c;
}

int connectTcp(const std::string& host, std::uint16_t port, int timeoutMs, std::ostream& err) {
    UniqueFd fd(socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
    if (!fd)
        return -1;
    auto addr = makeSockaddr(host, port);
    int rc = connect(fd.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    if (rc < 0 && errno != EINPROGRESS) {
        return -1;
    }
    if (rc < 0) {
        const auto deadline = Clock::now() + std::chrono::milliseconds(std::max(0, timeoutMs));
        pollfd pending{.fd = fd.get(), .events = POLLOUT, .revents = 0};
        for (;;) {
            const auto remaining = std::max(Clock::duration::zero(), deadline - Clock::now());
            rc = poll(&pending, 1, static_cast<int>(std::chrono::ceil<std::chrono::milliseconds>(remaining).count()));
            if (rc < 0 && errno == EINTR && Clock::now() < deadline)
                continue;
            if (rc == 0) {
                errno = ETIMEDOUT;
                return -1;
            }
            if (rc < 0 || (pending.revents & POLLNVAL) != 0)
                return -1;
            break;
        }
        int soerr = 0;
        socklen_t sl = sizeof(soerr);
        if (getsockopt(fd.get(), SOL_SOCKET, SO_ERROR, &soerr, &sl) < 0)
            return -1;
        if (soerr != 0) {
            errno = soerr;
            return -1;
        }
    }
    setNonblock(fd.get());
    static_cast<void>(err);
    return fd.release();
}

}  // namespace logi::flow::cli
