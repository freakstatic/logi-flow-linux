#include "logi/flow/cli/SocketUtil.hpp"

#include <fcntl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/time.h>

#include <cerrno>
#include <chrono>
#include <csignal>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
namespace cli = logi::flow::cli;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

void require(bool condition, const std::string& message) {
    if (!condition)
        throw std::runtime_error(message);
}

struct SocketPair {
    cli::UniqueFd sender;
    cli::UniqueFd receiver;

    SocketPair() {
        int fds[2];
        require(socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0, "socketpair failed");
        sender.reset(fds[0]);
        receiver.reset(fds[1]);
        const int smallBuffer = 4096;
        require(setsockopt(sender.get(), SOL_SOCKET, SO_SNDBUF, &smallBuffer, sizeof(smallBuffer)) == 0,
                "setsockopt failed");
    }
};

bool drain(int fd, std::string* received) {
    char buffer[8192];
    for (;;) {
        const auto n = recv(fd, buffer, sizeof(buffer), MSG_DONTWAIT);
        if (n > 0) {
            received->append(buffer, static_cast<std::size_t>(n));
        } else if (n == 0) {
            return true;
        } else if (errno != EINTR) {
            require(errno == EAGAIN || errno == EWOULDBLOCK, "unexpected receive error");
            return false;
        }
    }
}

void testFifoAndBackpressure() {
    SocketPair sockets;
    cli::AsyncSessionWriter::Limits limits;
    limits.flushOnEnqueue = false;
    limits.maxFlushBytes = 4096;
    cli::AsyncSessionWriter writer(sockets.sender.get(), limits);
    std::string expected;
    const auto start = Clock::now();
    for (int i = 0; i < 32; ++i) {
        const std::string clipboard(32768, static_cast<char>(i));
        const std::string heartbeat = "heartbeat-" + std::to_string(i);
        require(cli::writeAll(sockets.sender.get(), clipboard), "clipboard enqueue failed");
        require(cli::writeAll(sockets.sender.get(), heartbeat), "heartbeat enqueue failed");
        expected += clipboard + heartbeat;
    }
    require(Clock::now() - start < 500ms, "enqueue waited on a slow reader");
    require(writer.pending() && writer.pendingBytes() == expected.size(), "queued byte accounting wrong");
    std::string received;
    require(!drain(sockets.receiver.get(), &received) && received.empty(), "enqueue wrote directly to socket");

    require(writer.flush(), "initial flush failed");
    drain(sockets.receiver.get(), &received);
    require(received.size() == limits.maxFlushBytes, "flush ignored its byte budget");
    // With no reader, repeated flushes must stop immediately at backpressure.
    const auto blockedStart = Clock::now();
    for (int i = 0; i < 100; ++i)
        require(writer.flush(), "backpressure treated as a transport failure");
    require(Clock::now() - blockedStart < 500ms && writer.pending(), "flush blocked on a slow reader");
    const std::string finalFrame = "final-control-frame";
    require(cli::writeAll(sockets.sender.get(), finalFrame), "enqueue under backpressure failed");
    expected += finalFrame;

    const auto deadline = Clock::now() + 5s;
    while (writer.pending() && Clock::now() < deadline) {
        require(writer.flush(), "FIFO flush failed");
        drain(sockets.receiver.get(), &received);
    }
    drain(sockets.receiver.get(), &received);
    require(!writer.pending() && !writer.failed() && writer.pendingBytes() == 0, "queue failed to drain");
    require(received == expected, "clipboard/heartbeat frame bytes were reordered or truncated");
}

void testQueueCapFailsClosed() {
    SocketPair sockets;
    cli::AsyncSessionWriter::Limits limits;
    limits.maxQueuedBytes = 16;
    limits.flushOnEnqueue = false;
    limits.maxFlushBytes = 4;
    cli::AsyncSessionWriter writer(sockets.sender.get(), limits);
    require(cli::writeAll(sockets.sender.get(), "12345678"), "first cap enqueue failed");
    require(cli::writeAll(sockets.sender.get(), "abcdefgh"), "exact cap enqueue failed");
    require(writer.flush(), "partial frame flush failed");
    require(writer.pendingBytes() == 16, "partial frame storage no longer counted against cap");
    require(!cli::writeAll(sockets.sender.get(), "!"), "queue cap was not enforced");
    require(writer.failed() && !writer.pending() && !writer.flush(), "overflow did not fail closed");
    require(!cli::writeAll(sockets.sender.get(), "later"), "failed queue accepted more frames");
    std::string received;
    require(drain(sockets.receiver.get(), &received) && received == "1234", "truncated stream not shut down");
}

void testPreparedFrameAndControlShareFifo() {
    SocketPair sockets;
    cli::AsyncSessionWriter writer(sockets.sender.get());
    const std::string file(1024 * 1024, 'F');
    const auto start = Clock::now();
    require(writer.queueFrame(file), "prepared file enqueue failed");
    require(writer.pending(), "slow reader did not leave a pending bulk frame");
    require(writer.sendControlFrame("heartbeat"), "control enqueue behind file failed");
    require(cli::writeAll(sockets.sender.get(), "legacy-control"), "compatibility control enqueue failed");
    require(Clock::now() - start < 500ms, "prepared file/control waited for socket writability");
    std::string received;
    const auto deadline = Clock::now() + 5s;
    while (writer.pending() && Clock::now() < deadline) {
        drain(sockets.receiver.get(), &received);
        require(writer.flush(), "prepared FIFO flush failed");
    }
    drain(sockets.receiver.get(), &received);
    require(!writer.pending() && received == file + "heartbeatlegacy-control",
            "control bytes interleaved into file frame");
}

void testOversizedFrame() {
    SocketPair sockets;
    cli::AsyncSessionWriter::Limits limits;
    limits.maxQueuedBytes = 4;
    cli::AsyncSessionWriter writer(sockets.sender.get(), limits);
    require(!cli::writeAll(sockets.sender.get(), "12345") && writer.failed(), "oversized frame accepted");
    std::string received;
    require(drain(sockets.receiver.get(), &received) && received.empty(), "oversized frame partially sent");
}

void testAbsoluteFrameDeadline() {
    for (const bool expireDuringEnqueue : {false, true}) {
        SocketPair sockets;
        cli::AsyncSessionWriter::Limits limits;
        limits.frameTimeout = 20ms;
        limits.flushOnEnqueue = false;
        limits.maxFlushBytes = 4;
        cli::AsyncSessionWriter writer(sockets.sender.get(), limits);
        require(cli::writeAll(sockets.sender.get(), "12345678"), "deadline enqueue failed");
        require(writer.flush(), "deadline partial flush failed");
        std::string received;
        drain(sockets.receiver.get(), &received);
        require(received == "1234", "deadline test did not partially write frame");
        std::this_thread::sleep_for(35ms);
        const bool result = expireDuringEnqueue ? cli::writeAll(sockets.sender.get(), "late") : writer.flush();
        require(!result && writer.failed(), "partial progress reset the frame's absolute deadline");
        require(!cli::writeAll(sockets.sender.get(), "later"), "expired queue accepted a frame");
        require(drain(sockets.receiver.get(), &received) && received == "1234", "expired stream not shut down");
    }
}

volatile std::sig_atomic_t pipeSignals = 0;
volatile std::sig_atomic_t alarmSignals = 0;
void pipeHandler(int) {
    pipeSignals = 1;
}
void alarmHandler(int) {
    alarmSignals = 1;
}

void testPeerCloseNoSigpipe() {
    struct sigaction action{};
    struct sigaction previous{};
    action.sa_handler = pipeHandler;
    sigemptyset(&action.sa_mask);
    require(sigaction(SIGPIPE, &action, &previous) == 0, "SIGPIPE handler install failed");
    bool passed = false;
    {
        SocketPair sockets;
        cli::AsyncSessionWriter writer(sockets.sender.get());
        sockets.receiver.reset();
        passed = !cli::writeAll(sockets.sender.get(), "queued") && !writer.flush() && writer.failed() &&
                 !cli::writeAll(sockets.sender.get(), "later");
    }
    {
        SocketPair sockets;
        sockets.receiver.reset();
        passed = passed && !cli::writeAll(sockets.sender.get(), "direct");
    }
    sigaction(SIGPIPE, &previous, nullptr);
    require(passed && !pipeSignals, "closed peer did not fail safely without SIGPIPE");
}

void testScopeAndDescriptorReuse() {
    SocketPair session;
    SocketPair control;
    const int oldFd = session.sender.get();
    {
        cli::AsyncSessionWriter writer(oldFd);
        require(cli::writeAll(control.sender.get(), "control"), "unregistered control write failed");
        std::string received;
        drain(control.receiver.get(), &received);
        require(received == "control", "session registration affected another descriptor");
        bool duplicateRejected = false;
        try {
            cli::AsyncSessionWriter duplicate(oldFd);
        } catch (const std::logic_error&) {
            duplicateRejected = true;
        }
        require(duplicateRejected, "duplicate registration silently replaced writer");
        require(cli::writeAll(oldFd, "queued") && writer.flush(), "scoped enqueue failed");
        received.clear();
        drain(session.receiver.get(), &received);
        require(received == "queued", "scoped frame missing");
    }
    require(cli::writeAll(oldFd, "direct"), "unregister did not restore direct writes");
    std::string received;
    drain(session.receiver.get(), &received);
    require(received == "direct", "post-scope write still queued");
    session.sender.reset();
    SocketPair reused;
    if (reused.sender.get() != oldFd) {
        require(dup2(reused.sender.get(), oldFd) == oldFd, "descriptor reuse failed");
        reused.sender.reset(oldFd);
    }
    require(cli::writeAll(reused.sender.get(), "new-session"), "reused descriptor retained stale writer");
    received.clear();
    drain(reused.receiver.get(), &received);
    require(received == "new-session", "reused descriptor write lost");
}

void testLegacyPreparedFrameBridge() {
    SocketPair session;
    SocketPair unrelated;
    std::string received;
    {
        cli::AsyncSessionWriter::Limits limits;
        limits.flushOnEnqueue = false;
        cli::AsyncSessionWriter writer(session.sender.get(), limits);
        require(cli::queueSessionFrame(session.sender.get(), "prepared"), "legacy prepared enqueue failed");
        require(cli::writeAll(session.sender.get(), "control"), "legacy control enqueue failed");
        require(writer.pendingBytes() == 15, "legacy bridge bypassed writer accounting");
        require(!drain(session.receiver.get(), &received) && received.empty(), "legacy bridge bypassed the FIFO");
        require(cli::queueSessionFrame(unrelated.sender.get(), "direct"), "unregistered bridge write failed");
        drain(unrelated.receiver.get(), &received);
        require(received == "direct", "session registration affected an unrelated socket");
        received.clear();
        require(writer.flush(), "legacy bridge flush failed");
        drain(session.receiver.get(), &received);
        require(received == "preparedcontrol", "legacy bridge reordered prepared/control frames");
    }
    received.clear();
    require(cli::queueSessionFrame(session.sender.get(), "after-scope"), "bridge retained a dead writer");
    drain(session.receiver.get(), &received);
    require(received == "after-scope", "post-scope bridge did not use bounded direct writes");
}

void testAbandonedQueueShutdown() {
    SocketPair sockets;
    {
        cli::AsyncSessionWriter::Limits limits;
        limits.flushOnEnqueue = false;
        cli::AsyncSessionWriter writer(sockets.sender.get(), limits);
        require(cli::writeAll(sockets.sender.get(), "abandoned"), "abandon enqueue failed");
    }
    require(!cli::writeAll(sockets.sender.get(), "later"), "abandoned frame allowed stream continuation");
    std::string received;
    require(drain(sockets.receiver.get(), &received), "abandoned queue did not shut down socket");
}

void testDirectWriteTotalDeadline() {
    SocketPair sockets;
    // The descriptor remains blocking: writeAll itself must use MSG_DONTWAIT.
    std::jthread reader([&](std::stop_token stop) {
        char buffer[1024];
        while (!stop.stop_requested()) {
            recv(sockets.receiver.get(), buffer, sizeof(buffer), MSG_DONTWAIT);
            std::this_thread::sleep_for(1ms);
        }
    });
    const std::string largeFrame(4 * 1024 * 1024, 'x');
    const auto start = Clock::now();
    const bool result = cli::writeAll(sockets.sender.get(), largeFrame, 40);
    const auto elapsed = Clock::now() - start;
    reader.request_stop();
    require(!result && elapsed >= 20ms && elapsed < 300ms, "direct write reset its deadline on partial progress");
}

void testInterruptedDirectWriteDeadline() {
    SocketPair sockets;
    struct sigaction action{};
    struct sigaction previous{};
    action.sa_handler = alarmHandler;
    sigemptyset(&action.sa_mask);
    require(sigaction(SIGALRM, &action, &previous) == 0, "SIGALRM handler install failed");
    itimerval timer{};
    timer.it_value.tv_usec = 1000;
    timer.it_interval.tv_usec = 1000;
    require(setitimer(ITIMER_REAL, &timer, nullptr) == 0, "interrupt timer install failed");
    const auto start = Clock::now();
    const bool result = cli::writeAll(sockets.sender.get(), std::string(1024 * 1024, 'x'), 30);
    const auto elapsed = Clock::now() - start;
    timer = {};
    setitimer(ITIMER_REAL, &timer, nullptr);
    sigaction(SIGALRM, &previous, nullptr);
    require(alarmSignals && !result && elapsed >= 15ms && elapsed < 300ms,
            "EINTR retries did not respect the total deadline");
}

void testHighDescriptorConnect() {
    rlimit limit{};
    require(getrlimit(RLIMIT_NOFILE, &limit) == 0, "descriptor limit lookup failed");
    if (limit.rlim_cur <= FD_SETSIZE + 4) {
        std::cout << "high descriptor TCP case skipped: RLIMIT_NOFILE too low\n";
        return;
    }
    std::ostringstream errors;
    cli::UniqueFd server(cli::createTcpServer("127.0.0.1", 0, errors, "high-fd test"));
    require(static_cast<bool>(server), "loopback listener failed");
    sockaddr_in address{};
    socklen_t length = sizeof(address);
    require(getsockname(server.get(), reinterpret_cast<sockaddr*>(&address), &length) == 0,
            "listener address lookup failed");
    std::vector<cli::UniqueFd> reserved;
    do {
        reserved.emplace_back(open("/dev/null", O_RDONLY | O_CLOEXEC));
        require(static_cast<bool>(reserved.back()), "high descriptor reservation failed");
    } while (reserved.back().get() < FD_SETSIZE);
    cli::UniqueFd connected(cli::connectTcp("127.0.0.1", ntohs(address.sin_port), 1000, errors));
    require(connected.get() > FD_SETSIZE, "high descriptor TCP connection failed");
    cli::UniqueFd accepted(cli::acceptPending(server.get()));
    require(static_cast<bool>(accepted), "high descriptor connection was not accepted");
    require(cli::writeAll(connected.get(), "connected"), "high descriptor connection is not usable");
    std::string received;
    drain(accepted.get(), &received);
    require(received == "connected", "high descriptor connection lost data");
}
}  // namespace

int main() {
    try {
        testFifoAndBackpressure();
        testQueueCapFailsClosed();
        testPreparedFrameAndControlShareFifo();
        testOversizedFrame();
        testAbsoluteFrameDeadline();
        testPeerCloseNoSigpipe();
        testScopeAndDescriptorReuse();
        testLegacyPreparedFrameBridge();
        testAbandonedQueueShutdown();
        testDirectWriteTotalDeadline();
        testInterruptedDirectWriteDeadline();
        testHighDescriptorConnect();
    } catch (const std::exception& error) {
        std::cerr << "Session writer test failed: " << error.what() << '\n';
        return 1;
    }
    std::cout << "Session writer tests passed\n";
    return 0;
}
