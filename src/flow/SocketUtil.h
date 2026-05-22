#pragma once

#include "flow/MarconiCrypto.h"

#include <cstdint>
#include <iosfwd>
#include <set>
#include <string>
#include <netinet/in.h>

namespace logi::flow::cli {

struct UdpDatagram {
    Bytes data;
    std::string senderAddress;
    std::uint16_t senderPort = 0;
};

bool parseIp(const std::string &ip, in_addr *out);
bool isAnyAddress(const std::string &ip);
std::string sockaddrToIp(const sockaddr_in &addr);
std::set<std::string> localIpv4Addresses(bool includeLoopback = false);
std::string defaultIpv4BroadcastAddress(const std::string &bindAddress);
bool validIpOrAny(const std::string &ip);
void setNonblock(int fd, bool on = true);
int createUdpBind(const std::string &bindAddress, std::uint16_t port, std::ostream &err, const std::string &label, bool warnOnly = false);
int createTcpServer(const std::string &bindAddress, std::uint16_t port, std::ostream &err, const std::string &label);
bool writeUdpDatagram(const Bytes &frame, const std::string &address, std::uint16_t port);
bool recvUdpDatagram(int fd, UdpDatagram *d);
bool fdReadable(int fd, int timeoutMs);
bool fdWritable(int fd, int timeoutMs);
bool writeAll(int fd, const Bytes &data, int timeoutMs = 1000);
int acceptPending(int fd, std::string *ip = nullptr, std::uint16_t *port = nullptr);
int connectTcp(const std::string &host, std::uint16_t port, int timeoutMs, std::ostream &err);

} // namespace logi::flow::cli
