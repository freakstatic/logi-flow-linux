#pragma once

#include "core/UniqueFd.hpp"
#include "logi/flow/lib/MarconiCrypto.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <iosfwd>
#include <netinet/in.h>
#include <set>
#include <string>

namespace logi::flow::cli {

using logi::core::UniqueFd;
using logi::flow::lib::Bytes;

// Scoped, single-threaded session transport. Construct/use/destroy on the Flow
// loop thread, and destroy before closing/reusing fd. Does not own fd.
class AsyncSessionWriter {
public:
    struct Limits {
        bool flushOnEnqueue = true;
        std::size_t maxQueuedBytes = std::size_t{128} * 1024 * 1024;
        std::chrono::milliseconds frameTimeout{10000};
        std::size_t maxFlushBytes = std::size_t{256} * 1024;
        std::chrono::milliseconds maxFlushTime{2};
    };

    explicit AsyncSessionWriter(int fd);
    AsyncSessionWriter(int fd, Limits limits);
    ~AsyncSessionWriter();

    AsyncSessionWriter(const AsyncSessionWriter&) = delete;
    AsyncSessionWriter& operator=(const AsyncSessionWriter&) = delete;
    AsyncSessionWriter(AsyncSessionWriter&&) = delete;
    AsyncSessionWriter& operator=(AsyncSessionWriter&&) = delete;

    // true includes a healthy queue still waiting for socket writability. Never
    // waits for it. A failed/truncated stream is shut down and rejects all writes.
    [[nodiscard]] bool flush();
    [[nodiscard]] bool pending() const noexcept { return !_frames.empty(); }
    [[nodiscard]] bool failed() const noexcept { return _failed; }
    [[nodiscard]] int descriptor() const noexcept { return _fd; }
    // Retained frame storage, including any partially sent front frame.
    [[nodiscard]] std::size_t pendingBytes() const noexcept { return _queued_bytes; }

    // Explicit transport operations. Control frames preserve the established
    // synchronous error result on an empty FIFO; queued bulk frames never wait.
    // A true result may mean queued, not physically delivered to the peer.
    [[nodiscard]] bool sendControlFrame(const Bytes& data, int timeoutMs = 1000);
    [[nodiscard]] bool queueFrame(const Bytes& data);

private:
    friend bool writeAll(int fd, const Bytes& data, int timeoutMs);
    friend bool queueSessionFrame(int fd, const Bytes& data);
    using Clock = std::chrono::steady_clock;
    struct QueuedFrame {
        Bytes bytes;
        Clock::time_point deadline;
    };

    [[nodiscard]] bool enqueue(const Bytes& data);
    bool fail() noexcept;

    int _fd;
    Limits _limits;
    std::deque<QueuedFrame> _frames;
    std::size_t _queued_bytes = 0;
    std::size_t _offset = 0;
    bool _failed = false;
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
// Legacy fd bridge: on the writer's thread, registered tunnel descriptors join
// its FIFO; unregistered sockets use bounded direct I/O (not queue acceptance).
// Active protocol/clipboard adapters must take their writer explicitly.
[[nodiscard]] bool writeAll(int fd, const Bytes& data, int timeoutMs = 1000);
// Background-prepared payloads must never wait for writability on the reader.
// Registered sessions enqueue atomically; unregistered test/caller sockets use
// the ordinary bounded helper.
[[nodiscard]] bool queueSessionFrame(int fd, const Bytes& data);
[[nodiscard]] int acceptPending(int fd, std::string* ip = nullptr, std::uint16_t* port = nullptr);
[[nodiscard]] int connectTcp(const std::string& host, std::uint16_t port, int timeoutMs, std::ostream& err);

}  // namespace logi::flow::cli
