// Linker interposition ONLY in logi-flow-session-test-peer. Production binaries
// have neither these hooks nor the environment variable/file control surface.
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <poll.h>
#include <string>
#include <thread>

extern "C" ssize_t __real_send(int, const void*, size_t, int);
extern "C" int __real_poll(pollfd*, nfds_t, int);

namespace {
// Only the test peer's single socket/control event loop uses these hooks. HID
// workers are stubbed and never send network data. No crypto or clock is mocked.
std::deque<std::string> instructions;
int timeoutFd = -1;
int gateFd = -1;

std::string path(const char* name) {
    const char* root = std::getenv("LOGI_FLOW_TEST_IO_DIR");
    return root && *root ? std::string(root) + "/" + name : std::string{};
}

bool isLoopbackFlowSocket(int fd) {
    sockaddr_in local{};
    sockaddr_in remote{};
    socklen_t length = sizeof(local);
    if (getsockname(fd, reinterpret_cast<sockaddr*>(&local), &length) != 0 || local.sin_family != AF_INET)
        return false;
    length = sizeof(remote);
    if (getpeername(fd, reinterpret_cast<sockaddr*>(&remote), &length) != 0 || remote.sin_family != AF_INET)
        return false;
    // A control client can coincidentally receive ephemeral source port 59869.
    // Never interpret the daemon's accepted control socket as a Flow socket.
    if (ntohs(local.sin_port) == 59900)
        return false;
    return (ntohl(local.sin_addr.s_addr) >> 24) == 127 && (ntohl(remote.sin_addr.s_addr) >> 24) == 127 &&
           (ntohs(local.sin_port) == 59869 || ntohs(remote.sin_port) == 59869);
}

void trace(const std::string& event) {
    const auto file = path("fault.trace");
    if (file.empty())
        return;
    const int savedErrno = errno;
    std::ofstream(file, std::ios::app) << event << '\n';
    errno = savedErrno;
}

std::string nextInstruction() {
    if (instructions.empty()) {
        const auto file = path("fault.plan");
        if (file.empty())
            return {};
        std::ifstream input(file);
        if (!input)
            return {};
        std::string line;
        while (std::getline(input, line)) {
            if (!line.empty())
                instructions.push_back(line);
        }
        input.close();
        if (unlink(file.c_str()) != 0)
            _exit(96);
    }
    if (instructions.empty())
        return {};
    auto instruction = instructions.front();
    instructions.pop_front();
    return instruction;
}

void readGate() {
    const auto entered = path("gate.entered");
    const auto release = path("gate.release");
    std::ofstream(entered) << "waiting\n";
    trace("gate-entered");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (access(release.c_str(), F_OK) != 0) {
        if (std::chrono::steady_clock::now() >= deadline) {
            trace("gate-expired");
            _exit(97);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    unlink(release.c_str());
    trace("gate-released");
}
}  // namespace

extern "C" ssize_t __wrap_send(int fd, const void* data, size_t length, int flags) {
    const int entryErrno = errno;
    const auto sendReal = [&](size_t size) {
        errno = entryErrno;  // File/socket inspection must not alter unarmed behavior.
        return __real_send(fd, data, size, flags);
    };
    if (path("fault.plan").empty() || !isLoopbackFlowSocket(fd))
        return sendReal(length);
    const auto instruction = nextInstruction();
    if (instruction.empty())
        return sendReal(length);
    trace(instruction);
    if (instruction == "short") {
        const auto result = sendReal(std::min(length, size_t{17}));
        trace("short-result=" + std::to_string(result));
        return result;
    }
    if (instruction == "eintr") {
        errno = EINTR;
        return -1;
    }
    if (instruction == "eagain" || instruction == "timeout") {
        if (instruction == "timeout")
            timeoutFd = fd;
        errno = EAGAIN;
        return -1;
    }
    if (instruction == "epipe") {
        errno = EPIPE;
        return -1;
    }
    if (instruction == "zero")
        return 0;
    if (instruction == "gate") {
        const auto result = sendReal(length);
        if (result != static_cast<ssize_t>(length))
            _exit(98);
        gateFd = fd;
        return result;
    }
    if (instruction == "pass")
        return sendReal(length);
    trace("unknown-instruction");
    _exit(99);
}

extern "C" int __wrap_poll(pollfd* fds, nfds_t count, int timeout) {
    const int entryErrno = errno;
    if (count == 1 && fds[0].fd == timeoutFd && (fds[0].events & POLLOUT)) {
        timeoutFd = -1;
        fds[0].revents = 0;
        trace("writable-timeout");
        errno = entryErrno;
        return 0;
    }
    if (count == 1 && fds[0].fd == gateFd && (fds[0].events & POLLIN)) {
        gateFd = -1;
        readGate();  // Parent queues data before releasing the real poll.
    }
    errno = entryErrno;
    return __real_poll(fds, count, timeout);
}
