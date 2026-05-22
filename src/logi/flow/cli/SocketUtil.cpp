#include "logi/flow/cli/SocketUtil.hpp"

#include "logi/flow/cli/CliCommon.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstring>
#include <iostream>
#include <memory>

namespace logi::flow::cli {

bool parseIp(const std::string& ip, in_addr* out) {
    return inet_pton(AF_INET, ip.c_str(), out) == 1;
}

bool isAnyAddress(const std::string& ip) noexcept {
    return ip.empty() || ip == "0.0.0.0" || ip == "::";
}

std::string sockaddrToIp(const sockaddr_in& addr) {
    char buf[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &addr.sin_addr, buf, sizeof(buf));
    return buf;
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
    inet_pton(AF_INET, address.c_str(), &addr.sin_addr);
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
    UniqueFd fd(socket(AF_INET, SOCK_DGRAM, 0));
    if (!fd) {
        if (!warnOnly)
            err << "socket failed for " << label << ": " << strerror(errno) << "\n";
        return -1;
    }
    int one = 1;
    setsockopt(fd.get(), SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    setsockopt(fd.get(), SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    auto addr = makeSockaddr(bindAddress, port);
    if (bind(fd.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        if (!warnOnly)
            err << "bind failed for " << label << " " << bindAddress << ":" << port << ": " << strerror(errno) << "\n";
        return -1;
    }
    setNonblock(fd.get());
    return fd.release();
}

int createTcpServer(const std::string& bindAddress, std::uint16_t port, std::ostream& err, const std::string& label) {
    UniqueFd fd(socket(AF_INET, SOCK_STREAM, 0));
    if (!fd) {
        err << "socket failed for " << label << ": " << strerror(errno) << "\n";
        return -1;
    }
    int one = 1;
    setsockopt(fd.get(), SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    auto addr = makeSockaddr(bindAddress, port);
    if (bind(fd.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        err << "bind failed for " << label << " " << bindAddress << ":" << port << ": " << strerror(errno) << "\n";
        return -1;
    }
    if (listen(fd.get(), 4) < 0) {
        err << "listen failed for " << label << ": " << strerror(errno) << "\n";
        return -1;
    }
    setNonblock(fd.get());
    return fd.release();
}

bool writeUdpDatagram(const Bytes& frame, const std::string& address, std::uint16_t port) {
    UniqueFd fd(socket(AF_INET, SOCK_DGRAM, 0));
    if (!fd)
        return false;
    int one = 1;
    setsockopt(fd.get(), SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    auto addr = makeSockaddr(address, port);
    ssize_t n = sendto(fd.get(), frame.data(), frame.size(), 0, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    return n == static_cast<ssize_t>(frame.size());
}

bool recvUdpDatagram(int fd, UdpDatagram* d) {
    std::array<char, 65536> buf{};
    sockaddr_in from{};
    socklen_t len = sizeof(from);
    ssize_t n = recvfrom(fd, buf.data(), buf.size(), MSG_DONTWAIT, reinterpret_cast<sockaddr*>(&from), &len);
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
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(fd, &rfds);
    timeval tv{};
    tv.tv_sec = timeoutMs / 1000;
    tv.tv_usec = (timeoutMs % 1000) * 1000;
    return select(fd + 1, &rfds, nullptr, nullptr, &tv) > 0 && FD_ISSET(fd, &rfds);
}

bool fdWritable(int fd, int timeoutMs) {
    if (fd < 0)
        return false;
    fd_set wfds;
    FD_ZERO(&wfds);
    FD_SET(fd, &wfds);
    timeval tv{};
    tv.tv_sec = timeoutMs / 1000;
    tv.tv_usec = (timeoutMs % 1000) * 1000;
    return select(fd + 1, nullptr, &wfds, nullptr, &tv) > 0 && FD_ISSET(fd, &wfds);
}

bool writeAll(int fd, const Bytes& data, int timeoutMs) {
    std::size_t off = 0;
    while (off < data.size()) {
        int flags = 0;
#ifdef MSG_NOSIGNAL
        flags |= MSG_NOSIGNAL;
#endif
        ssize_t n = send(fd, data.data() + off, data.size() - off, flags);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (!fdWritable(fd, timeoutMs))
                return false;
            continue;
        }
        if (n <= 0)
            return false;
        off += static_cast<std::size_t>(n);
    }
    return true;
}

int acceptPending(int fd, std::string* ip, std::uint16_t* port) {
    sockaddr_in addr{};
    socklen_t len = sizeof(addr);
    int c = accept(fd, reinterpret_cast<sockaddr*>(&addr), &len);
    if (c >= 0) {
        setNonblock(c);
        if (ip)
            *ip = sockaddrToIp(addr);
        if (port)
            *port = ntohs(addr.sin_port);
    }
    return c;
}

int connectTcp(const std::string& host, std::uint16_t port, int timeoutMs, std::ostream& err) {
    UniqueFd fd(socket(AF_INET, SOCK_STREAM, 0));
    if (!fd)
        return -1;
    setNonblock(fd.get());
    auto addr = makeSockaddr(host, port);
    int rc = connect(fd.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    if (rc < 0 && errno != EINPROGRESS) {
        return -1;
    }
    if (rc < 0) {
        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(fd.get(), &wfds);
        timeval tv{};
        tv.tv_sec = timeoutMs / 1000;
        tv.tv_usec = (timeoutMs % 1000) * 1000;
        rc = select(fd.get() + 1, nullptr, &wfds, nullptr, &tv);
        if (rc <= 0) {
            return -1;
        }
        int soerr = 0;
        socklen_t sl = sizeof(soerr);
        getsockopt(fd.get(), SOL_SOCKET, SO_ERROR, &soerr, &sl);
        if (soerr != 0) {
            errno = soerr;
            return -1;
        }
    }
    setNonblock(fd.get());
    (void)err;
    return fd.release();
}

}  // namespace logi::flow::cli
