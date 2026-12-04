// Scripted peer for the production CLI session loops. No Windows host, fixture
// directory, real device, captured key, or protocol state-machine copy is used.
#include "logi/flow/lib/FlowProtocol.hpp"
#include "logi/flow/lib/GlobalDataReassembler.hpp"
#include "logi/flow/lib/PlaintextPacket.hpp"
#include "logi/flow/lib/ProtocolContext.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <poll.h>
#include <random>
#include <signal.h>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {
namespace flow = logi::flow::lib;
namespace fs = std::filesystem;
using flow::Bytes;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr int kTunnelPort = 59869;
constexpr int kControlPort = 59900;
const std::string kLocalHost = "linux-test";
const std::string kRemoteHost = "windows-script";

void require(bool condition, const std::string& message) {
    if (!condition)
        throw std::runtime_error(message);
}

Bytes heartbeatPayload(unsigned char currentTime) {
    // Independent expected bytes for synthetic timestamps (0, currentTime).
    return Bytes(15, '\0') + static_cast<char>(currentTime);
}

std::uint64_t heartbeatTimestamp(const Bytes& payload, std::size_t offset) {
    require(payload.size() == 16, "heartbeat must contain two i64 timestamps");
    std::uint64_t value = 0;
    for (std::size_t i = offset; i < offset + 8; ++i)
        value = (value << 8) | static_cast<unsigned char>(payload[i]);
    return value;
}

class Fd {
public:
    explicit Fd(int value = -1) : fd_(value) {}
    ~Fd() {
        if (fd_ >= 0)
            close(fd_);
    }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    Fd(Fd&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
    int get() const { return fd_; }
    void reset() {
        if (fd_ >= 0)
            close(std::exchange(fd_, -1));
    }

private:
    int fd_;
};

sockaddr_in address(const std::string& ip, int port) {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    require(inet_pton(AF_INET, ip.c_str(), &addr.sin_addr) == 1, "invalid test IP");
    return addr;
}

bool readable(int fd, int timeoutMs) {
    pollfd item{fd, POLLIN, 0};
    int result;
    do {
        result = poll(&item, 1, timeoutMs);
    } while (result < 0 && errno == EINTR);
    require(result >= 0, "poll failed");
    return result > 0;
}

void sendBytes(int fd, const Bytes& bytes) {
    require(!bytes.empty(), "attempted to send an empty built frame");
    std::size_t sent = 0;
    while (sent < bytes.size()) {
        const auto count = send(fd, bytes.data() + sent, bytes.size() - sent, MSG_NOSIGNAL);
        if (count < 0 && errno == EINTR)
            continue;
        require(count > 0, "test peer send failed");
        sent += static_cast<std::size_t>(count);
    }
}

Fd listenOn(const std::string& ip, int port) {
    Fd fd(socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
    require(fd.get() >= 0, "test listener socket failed");
    int reuse = 1;
    setsockopt(fd.get(), SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    auto addr = address(ip, port);
    require(bind(fd.get(), reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0,
            "test listener bind failed (stop conflicting wildcard Flow listeners): " + ip);
    require(listen(fd.get(), 4) == 0, "test listener listen failed");
    return fd;
}

Fd connectTo(const std::string& target, int port, const std::string& source) {
    Fd fd(socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
    require(fd.get() >= 0, "test connect socket failed");
    auto local = address(source, 0);
    require(bind(fd.get(), reinterpret_cast<sockaddr*>(&local), sizeof(local)) == 0, "test source bind failed");
    auto remote = address(target, port);
    if (connect(fd.get(), reinterpret_cast<sockaddr*>(&remote), sizeof(remote)) != 0)
        return Fd{};
    return fd;
}

Bytes readFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

struct TempDirectory {
    fs::path path;
    TempDirectory() {
        auto base = fs::exists("/tmp/opencode") ? fs::path("/tmp/opencode") : fs::temp_directory_path();
        std::string pattern = (base / "flow-session-test-XXXXXX").string();
        require(mkdtemp(pattern.data()) != nullptr, "mkdtemp failed");
        path = pattern;
    }
    ~TempDirectory() {
        std::error_code ignored;
        fs::remove_all(path, ignored);  // Only the unique directory owned by this test.
    }
};

class Daemon {
public:
    TempDirectory directory;
    // All traffic, including presence broadcasts, is confined to loopback.
    const std::string localIp = "127.79." + std::to_string(getpid() % 200 + 1) + ".1";
    const std::string remoteIp = "127.79." + std::to_string(getpid() % 200 + 1) + ".2";
    fs::path state = directory.path / "peer.conf";

    void writeSavedPeer(bool confirmed = false) const {
        std::ofstream out(state);
        out << "peerAddress=" << remoteIp << "\npeerHostName=" << kRemoteHost << "\nlocalHostName=" << kLocalHost
            << "\nlocalChannel=0\npeerChannel=1\nsettingsCounter=90\nconfirmed=" << (confirmed ? "true" : "false")
            << "\nenabled=true\n";
        require(bool(out), "saved-peer fixture write failed");
    }

    void start(const std::string& executable, bool noReconnect, bool saved = false, bool failStorage = false,
               bool daemonCommand = false, bool armPairing = true, bool fixedPeer = false) {
        if (!fs::exists(directory.path / "owner-host"))
            std::ofstream(directory.path / "owner-host") << "0\n";
        // Fail before sending control requests if a real daemon owns these
        // addresses (including a wildcard listener). Never commandeer it.
        {
            auto tunnelReservation = listenOn(localIp, kTunnelPort);
            auto controlReservation = listenOn(localIp, kControlPort);
        }
        if (saved) {
            // Start provisional to prove DeviceConnect/owner are not sufficient
            // to report confirmed pairing without the Settings exchange.
            writeSavedPeer();
        }
        if (failStorage) {
            std::ofstream(directory.path / "not-a-directory") << "storage failure fixture";
            state = directory.path / "not-a-directory/peer.conf";
        }
        std::vector<std::string> args{executable,         daemonCommand ? "daemon" : "serve-peer",
                                      "--bind",           localIp,
                                      "--broadcast",      remoteIp,
                                      "--control-bind",   localIp,
                                      "--control-port",   std::to_string(kControlPort),
                                      "--flow-channel",   "0",
                                      "--local-hostname", kLocalHost,
                                      "--state-file",     state.string(),
                                      "--forever"};
        if (!daemonCommand)
            args.emplace_back("--manual-advertise");
        if (noReconnect)
            args.emplace_back("--no-reconnect");
        if (fixedPeer) {
            args.emplace_back("--peer");
            args.emplace_back(remoteIp);
        }
        std::vector<char*> argv;
        for (auto& arg : args)
            argv.push_back(arg.data());
        argv.push_back(nullptr);
        const auto config = (directory.path / "config").string();
        const auto home = directory.path.string();
        Fd log(open((directory.path / "peer.log").c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600));
        require(log.get() >= 0, "open child log failed");
        const auto parentPid = getpid();
        pid_ = fork();
        require(pid_ >= 0, "fork failed");
        if (pid_ == 0) {
            // CTest may kill the harness on timeout; do not leave a test daemon.
            if (prctl(PR_SET_PDEATHSIG, SIGKILL) != 0 || getppid() != parentPid)
                _exit(127);
            dup2(log.get(), STDOUT_FILENO);
            dup2(log.get(), STDERR_FILENO);
            setenv("HOME", home.c_str(), 1);
            setenv("XDG_CONFIG_HOME", config.c_str(), 1);
            setenv("XDG_STATE_HOME", home.c_str(), 1);
            setenv("LOGI_FLOW_TEST_IO_DIR", home.c_str(), 1);
            setenv("LOGI_FLOW_DEVICE", "/dev/hidraw999", 1);  // Stubbed; never opened.
            execv(executable.c_str(), argv.data());
            _exit(127);
        }
        const auto deadline = Clock::now() + 6s;
        while (Clock::now() < deadline) {
            int status;
            const auto exited = waitpid(pid_, &status, WNOHANG);
            if (exited == pid_) {
                pid_ = -1;
                throw std::runtime_error("test daemon exited before readiness");
            }
            require(exited == 0, "cannot check test daemon readiness");
            auto socket = connectTo(localIp, kControlPort, remoteIp);
            if (socket.get() >= 0) {
                sendBytes(socket.get(), "status\n");
                require(readable(socket.get(), 4000), "daemon readiness status timed out");
                char reply[4096];
                require(recv(socket.get(), reply, sizeof(reply), 0) > 0, "daemon readiness status closed");
                // Fresh inbound tests must request an explicit pairing window.
                // Startup/security tests deliberately leave it closed.
                if (armPairing && !daemonCommand && !saved && !fs::exists(state))
                    control("advertise ms=30000");
                return;
            }
            std::this_thread::sleep_for(20ms);
        }
        throw std::runtime_error("test daemon failed to start (check loopback port conflicts)");
    }

    void stop() {
        if (pid_ > 0) {
            kill(pid_, SIGTERM);
            int status;
            while (waitpid(pid_, &status, 0) < 0 && errno == EINTR) {
            }
            pid_ = -1;
        }
    }

    ~Daemon() {
        stop();
        if (std::uncaught_exceptions() > 0)
            std::cerr << "--- test peer log ---\n" << readFile(directory.path / "peer.log");
    }

    Bytes control(const Bytes& command, bool expectSuccess = true) const {
        auto fd = connectTo(localIp, kControlPort, remoteIp);
        require(fd.get() >= 0, "cannot connect to test control port");
        sendBytes(fd.get(), command + "\n");
        Bytes reply;
        const auto deadline = Clock::now() + 5s;
        while (reply.find('\n') == Bytes::npos) {
            const auto remaining =
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
            require(remaining > 0 && readable(fd.get(), static_cast<int>(remaining)), "control response timed out");
            char bytes[4096];
            const auto n = recv(fd.get(), bytes, sizeof(bytes), 0);
            require(n > 0, "control closed without a response");
            reply.append(bytes, static_cast<std::size_t>(n));
        }
        require(reply.starts_with(expectSuccess ? "ok" : "error"), "unexpected control result: " + reply);
        return reply;
    }

    void requireStateCleared() const {
        require(!fs::exists(state) && !fs::exists(state.string() + ".last"), "removal retained peer snapshots");
        require(fs::exists(state.string() + ".remove-pending"), "removal did not leave the reconnect guard");
        const auto status = control("status");
        require(
            status.find("connected=0 ready=0 paired=0") != Bytes::npos && status.find("advertising=0") != Bytes::npos,
            "removed daemon is still paired or advertising: " + status);
    }

    void armFault(const std::string& instructions) const {
        require(!fs::exists(directory.path / "fault.plan"), "previous fault plan was not consumed");
        fs::remove(directory.path / "gate.entered");
        fs::remove(directory.path / "gate.release");
        std::ofstream(directory.path / "fault.trace", std::ios::trunc).close();
        {
            std::ofstream output(directory.path / "fault.pending");
            output << instructions;
            require(bool(output), "could not stage transport fault plan");
        }
        fs::rename(directory.path / "fault.pending", directory.path / "fault.plan");
    }

    void requireFaultTrace(const std::string& expected) const {
        require(!fs::exists(directory.path / "fault.plan"), "transport fault did not reach a Flow write");
        const auto trace = readFile(directory.path / "fault.trace");
        require(trace == expected, "unexpected transport fault trace: " + trace);
    }

    void awaitReadGate() const {
        const auto deadline = Clock::now() + 4s;
        while (!fs::exists(directory.path / "gate.entered")) {
            require(Clock::now() < deadline, "daemon did not reach the armed read gate");
            std::this_thread::sleep_for(1ms);
        }
    }

    void releaseReadGate() const {
        std::ofstream output(directory.path / "gate.release");
        output << "continue\n";
        require(bool(output), "could not release read gate");
    }

    Bytes awaitStatus(const std::string& expected) const {
        const auto deadline = Clock::now() + 6s;
        Bytes status;
        do {
            status = control("status");
            if (status.find(expected) != Bytes::npos)
                return status;
            std::this_thread::sleep_for(10ms);
        } while (Clock::now() < deadline);
        throw std::runtime_error("status did not settle to " + expected + ": " + status);
    }

private:
    pid_t pid_ = -1;
};

struct Packet {
    std::string klass;
    Bytes body;
    Bytes payload;
    Bytes tail;
    int outerPad = -1;
    int innerPad = -1;
};

class Peer {
public:
    Fd socket;
    const Bytes bootstrapId = flow::hexToBytes(flow::kBootstrapKeyIdHex);
    const Bytes bootstrapKey = flow::hexToBytes(flow::kBootstrapKeyHex);
    Bytes keyId;
    Bytes key;
    std::string error;

    explicit Peer(Fd fd) : socket(std::move(fd)) {}

    Bytes frame(int timeoutMs = 5000) {
        const auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
        Bytes frame;
        while (!flow::takeOneFrame(&buffer_, &frame)) {
            const auto remaining =
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
            require(remaining > 0 && readable(socket.get(), static_cast<int>(remaining)), "expected frame timed out");
            char bytes[8192];
            const auto n = recv(socket.get(), bytes, sizeof(bytes), 0);
            require(n > 0, "peer closed before the expected frame");
            buffer_.append(bytes, static_cast<std::size_t>(n));
        }
        return frame;
    }

    Packet receive(const std::string& expected, int timeoutMs = 5000) {
        flow::Frame parsed;
        require(flow::parseMarconiFrame(frame(timeoutMs), &parsed, &error), "frame parse failed: " + error);
        const bool bootstrap = parsed.keyId == bootstrapId;
        require(bootstrap || (!keyId.empty() && parsed.keyId == keyId), "unexpected frame key ID");
        Bytes plaintext;
        require(flow::decryptAesGcm(parsed, bootstrap ? bootstrapKey : key, &plaintext, &error),
                "frame decrypt failed: " + error);
        auto decoded = flow::parsePlaintextFarsPacket(plaintext);
        require(decoded.parsed(), "plaintext packet failed to parse");
        Packet packet{
            decoded.klass(), decoded.body, decoded.payload(), {}, static_cast<unsigned char>(plaintext[0]), -1};
        if (packet.klass == "DeviceDataPacket") {
            require(!bootstrap, "DeviceData used bootstrap rather than session outer encryption");
            packet.tail = flow::extractDeviceDataSettingsTail(packet.payload, bootstrapId);
            Bytes inner;
            require(flow::extractDeviceDataInnerFrame(packet.payload, &inner, &error), "missing inner frame");
            flow::Frame innerFrame;
            require(flow::parseMarconiFrame(inner, &innerFrame, &error) && innerFrame.keyId == bootstrapId,
                    "DeviceData inner frame is not bootstrap encrypted");
            Bytes innerPlaintext;
            require(flow::decryptAesGcm(innerFrame, bootstrapKey, &innerPlaintext, &error), "inner decrypt failed");
            auto innerPacket = flow::parsePlaintextFarsPacket(innerPlaintext);
            require(innerPacket.parsed(), "inner packet parse failed");
            packet.klass += "/" + innerPacket.klass();
            packet.payload = innerPacket.payload();
            packet.innerPad = static_cast<unsigned char>(innerPlaintext[0]);
        } else if (packet.klass == "GlobalDataPacket") {
            require(!bootstrap, "GlobalData used bootstrap rather than session encryption");
            auto global = flow::parseGlobalDataPayloadResult(packet.payload);
            require(bool(global), "GlobalData payload failed to parse");
            packet.klass += "/" + global.value().inner.klass;
            packet.payload = global.value().inner.payload;
        } else {
            require(bootstrap == (packet.klass != "HeartbeatPacket"), "unexpected bootstrap/session encryption");
        }
        require(packet.klass == expected, "expected " + expected + ", got " + packet.klass);
        return packet;
    }

    void quiet(int milliseconds) {
        if (buffer_.empty() && !readable(socket.get(), milliseconds))
            return;
        char byte;
        require(!buffer_.empty() || recv(socket.get(), &byte, 1, MSG_PEEK) > 0,
                "unexpected close during quiet interval");
        static_cast<void>(receive("<quiet interval>"));
    }

    void closed() {
        require(buffer_.empty(), "trailing bytes after expected final packet");
        require(readable(socket.get(), 5000), "peer did not close after removal/pairing phase");
        char byte;
        require(recv(socket.get(), &byte, 1, 0) == 0, "unexpected packet after expected final packet");
    }

    void send(const Bytes& bytes) { sendBytes(socket.get(), bytes); }

    Bytes readPrefix(std::size_t size) {
        Bytes result;
        const auto buffered = std::min(size, buffer_.size());
        result = buffer_.substr(0, buffered);
        buffer_.erase(0, buffered);
        while (result.size() < size) {
            require(readable(socket.get(), 5000), "partial write prefix timed out");
            char bytes[4096];
            const auto n = recv(socket.get(), bytes, std::min(sizeof(bytes), size - result.size()), 0);
            require(n > 0, "peer closed before partial write prefix");
            result.append(bytes, static_cast<std::size_t>(n));
        }
        return result;
    }

    void resetConnection() {
        linger reset{1, 0};
        require(setsockopt(socket.get(), SOL_SOCKET, SO_LINGER, &reset, sizeof(reset)) == 0,
                "could not configure abrupt peer disconnect");
        socket.reset();
    }

    Bytes settings(std::uint32_t counter = 100) {
        return flow::makeSettingsDeviceDataFrame(kRemoteHost, 1, 1, kLocalHost, 0, 1, counter, true, true, bootstrapId,
                                                 bootstrapKey, Bytes(84, 'T'), keyId, key, &error);
    }

    Bytes vacantSlotSettings(std::uint32_t counter = 100) {
        // Windows topology observed on 2026-10-18: channels 0/1 occupied, 2 vacant.
        const std::vector<flow::SettingsRow> rows{
            {.isCompact = false, .channel = 0, .keyboardChannel = 0xffffffffu, .hostName = kLocalHost, .enabled = 1},
            {.isCompact = false, .channel = 1, .keyboardChannel = 0xffffffffu, .hostName = kRemoteHost, .enabled = 1},
            {.isCompact = false, .channel = 2, .keyboardChannel = 0xffffffffu, .hostName = "", .enabled = 1},
        };
        return flow::makeSettingsDeviceDataFrameFromTemplateRows(rows, kLocalHost, 0, 0xffffffffu, kRemoteHost, 1,
                                                                 0xffffffffu, counter, true, true, bootstrapId,
                                                                 bootstrapKey, Bytes(84, 'T'), keyId, key, &error);
    }

    Bytes peerOnlySettings(std::uint32_t counter) {
        const std::vector<flow::SettingsRow> rows{
            {false, 0, 0xffffffffu, "", 1}, {false, 1, 1, kRemoteHost, 1}, {false, 2, 0xffffffffu, "", 1}};
        return flow::makeSettingsDeviceDataFrameFromTemplateRows(rows, kRemoteHost, 1, 1, "", 0, 0xffffffffu, counter,
                                                                 true, true, bootstrapId, bootstrapKey, Bytes(84, 'T'),
                                                                 keyId, key, &error);
    }

    Bytes removal() {
        return flow::makeRemoveFromFlowSettingsDeviceDataFrame(1, 0, 150, bootstrapId, bootstrapKey, {}, keyId, key,
                                                               &error);
    }

    enum class Startup {
        Existing,
        Fresh
    };

    void outboundHandshake(Startup startup = Startup::Existing, std::uint32_t initialCounter = 0) {
        const auto hello = receive("ClientHelloPacket");
        require(hello.outerPad == 71, "ClientHello padding changed");
        auto server = flow::makePeerServerHelloMaterial(hello.body, kRemoteHost, &error);
        require(!server.serverHelloBody.empty(), "test ServerHello material failed: " + error);
        keyId = server.sessionKeyId;
        key = server.sessionKey.asBytes();
        const Bytes response = flow::makeServerHelloFrame(server.serverHelloBody, bootstrapId, bootstrapKey, &error);
        // Fragment a real encrypted header and ciphertext across transport writes.
        send(response.substr(0, 17));
        std::this_thread::sleep_for(30ms);
        send(response.substr(17));
        require(receive("PromoteConnectionPacket").outerPad == 30, "PromoteConnection padding changed");
        const auto connect = receive("DeviceDataPacket/ClientDeviceConnectPacket");
        require(connect.outerPad == 9 && connect.innerPad == 81, "ClientDeviceConnect padding changed");
        const auto info = flow::parseDeviceConnectPayload(connect.payload);
        require(info && info->hostName == kLocalHost && info->channel == 0, "outbound DeviceConnect identity changed");
        quiet(120);  // No Settings burst before ServerDeviceConnect/Settings.
        send(flow::makeServerConnectDeviceDataFrame(kRemoteHost, 1, bootstrapId, bootstrapKey, keyId, key, &error));
        if (startup == Startup::Fresh) {
            // Do not send any peer Settings until Linux originates its current
            // local snapshot. This cannot pass with the old mutual wait.
            const auto initial = receive("DeviceDataPacket/SettingsPacket");
            const auto codec = flow::ProtocolContext::create(flow::legacyIdentitySnapshot()).value();
            const auto settings = codec.settings(initial.payload).value();
            require(settings.counter == initialCounter && settings.senderChannel == 0 && settings.rows.size() == 3 &&
                        settings.rows[0].hostName == kLocalHost && settings.rows[1].hostName.empty() &&
                        settings.rows[2].hostName.empty(),
                    "initial Settings invented a peer row or revision");
            for (std::size_t i = 0; i < settings.rows.size(); ++i)
                require(settings.rows[i].channel == i && settings.rows[i].enabled == 1 &&
                            (i == 0 || settings.rows[i].keyboardChannel == 0xffffffffu),
                        "initial Settings changed native vacant row encoding");
            require(settings.preferences.layout == "horizontal" && settings.preferences.on &&
                        !settings.preferences.ctrlKey && settings.preferences.copyPaste &&
                        settings.preferences.dragDrop && !settings.preferences.hotCorners && initial.outerPad == 26 &&
                        initial.innerPad == 84 && initial.tail == Bytes(84, '\0'),
                    "initial Settings preferences/framing changed");
        }
    }

    void inboundHandshake() {
        auto client = flow::makePeerClientHelloMaterial(kRemoteHost, &error);
        require(!client.clientHelloBody.empty(), "test ClientHello material failed");
        const auto hello = flow::makeClientHelloFrame(client.clientHelloBody, bootstrapId, bootstrapKey, &error);
        send(hello.substr(0, 17));
        std::this_thread::sleep_for(30ms);
        quiet(50);  // A partial header is not a complete hello.
        send(hello.substr(17));
        const auto server = receive("ServerHelloPacket");
        send(hello);
        const auto repeated = receive("ServerHelloPacket");
        require(server.body == repeated.body, "repeated ClientHello regenerated cached ServerHello material");
        require(server.outerPad == 71 && repeated.outerPad == 71, "ServerHello padding changed");
        Bytes clientObject;
        Bytes serverObject;
        Bytes publicKey;
        require(flow::extractClientHandshakeMaterial(client.clientHelloBody, nullptr, nullptr, &clientObject, &error),
                "test client object extract failed");
        require(flow::extractClientHandshakeMaterial(server.body, &publicKey, &keyId, &serverObject, &error),
                "test server object extract failed");
        const Bytes secret = flow::deriveX25519SharedSecret(client.privateKey.asBytes(), publicKey, &error);
        key = flow::deriveFromSecretAndSalt(secret, Bytes(1, '\x01') + clientObject + serverObject, 32, 1, "SHA512",
                                            &error);
        require(key.size() == 32, "test key derivation failed");
        // Coalesced bootstrap + session frames exercise both routing paths.
        send(flow::makePromoteConnectionFrame(kRemoteHost, bootstrapId, bootstrapKey, &error) +
             flow::makeClientConnectDeviceDataFrame(kRemoteHost, 1, bootstrapId, bootstrapKey, keyId, key, &error));
        const auto connect = receive("DeviceDataPacket/ServerDeviceConnectPacket");
        require(connect.outerPad == 9 && connect.innerPad == 81, "ServerDeviceConnect padding changed");
    }

private:
    Bytes buffer_;
};

void checkSettings(const Packet& packet, std::uint32_t expectedCounter, bool echoedTail = true) {
    require(flow::settingsCounterFromPayload(packet.payload, 0) == expectedCounter, "Settings reply counter changed");
    require(packet.outerPad == 26 && packet.innerPad == 84, "Settings padding lengths changed");
    require(packet.tail == Bytes(84, echoedTail ? 'T' : '\0'), "opaque keyboard-link Settings tail changed");
    const auto rows = flow::parseSettingsRows(packet.payload);
    require(!rows.empty(), "Settings rows missing");
    require(std::any_of(rows.begin(), rows.end(), [](const auto& row) { return row.hostName == kLocalHost; }),
            "Settings local row missing");
    require(std::any_of(rows.begin(), rows.end(), [](const auto& row) { return row.hostName == kRemoteHost; }),
            "Settings remote row missing");
}

Fd acceptPeer(int listener) {
    require(readable(listener, 6000), "daemon did not initiate outbound Flow connection");
    Fd accepted(accept4(listener, nullptr, nullptr, SOCK_CLOEXEC));
    require(accepted.get() >= 0, "test accept failed");
    return accepted;
}

void checkReconnectSuppressed(Daemon& daemon, int listener) {
    // Discovery after removal must not restore reconnect eligibility/state.
    Fd udp(socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0));
    require(udp.get() >= 0, "test UDP socket failed");
    auto source = address(daemon.remoteIp, 0);
    require(bind(udp.get(), reinterpret_cast<sockaddr*>(&source), sizeof(source)) == 0, "test UDP source bind failed");
    auto target = address(daemon.localIp, 59870);
    const auto beacon = flow::makeBeaconFrame(kRemoteHost, 1, flow::hexToBytes(flow::kBootstrapKeyIdHex),
                                              flow::hexToBytes(flow::kBootstrapKeyHex));
    require(!beacon.empty() && sendto(udp.get(), beacon.data(), beacon.size(), 0, reinterpret_cast<sockaddr*>(&target),
                                      sizeof(target)) == static_cast<ssize_t>(beacon.size()),
            "could not send post-removal discovery");
    require(!readable(listener, 1200), "removed session initiated a stale outbound reconnect");
    auto stale = connectTo(daemon.localIp, kTunnelPort, daemon.remoteIp);
    require(stale.get() >= 0, "guard test could not reach listening daemon");
    require(readable(stale.get(), 3000), "remove guard did not reject stale inbound TCP connection");
    char byte;
    require(recv(stale.get(), &byte, 1, 0) == 0, "guarded inbound connection received unexpected data");
    daemon.requireStateCleared();
}

void ownershipRoundTrip(Daemon& daemon, Peer& peer) {
    // Exercise the real session's owner state independently of connection ready.
    // The test-only HID probe models the configured mouse leaving and returning;
    // keyboard switches and SetCurrentHost ACKs must not claim clipboard owner.
    std::ofstream(daemon.directory.path / "owner-host") << "1\n";
    daemon.awaitStatus("flowMouseLocal=0");
    peer.send(flow::makeGlobalSetOwnerFrame(kRemoteHost, flow::SetOwnerPayload{kLocalHost, 2, kRemoteHost, 1},
                                            peer.keyId, peer.key, &peer.error));
    daemon.awaitStatus("flowOwnerHostHex=" + flow::bytesToHex(kRemoteHost) + " flowOwnerOs=1");
    peer.quiet(150);  // No self-owner reply to the peer's authoritative announcement.
    std::ofstream(daemon.directory.path / "owner-host") << "-1\n";
    daemon.awaitStatus("flowMouseLocal=unknown");
    peer.send(flow::makeSetCurrentHostDeviceDataFrame(1, peer.bootstrapId, peer.bootstrapKey, peer.keyId, peer.key,
                                                      &peer.error));
    peer.quiet(150);  // A switch ACK plus unknown mouse must not invent local ownership.
    auto switchesBeforeReturn = readFile(daemon.directory.path / "hid-switches");
    for (unsigned direction : {0u, 1u}) {
        peer.send(flow::makeInitiateFlowDeviceDataFrame(1, direction, 0.5f, peer.bootstrapId, peer.bootstrapKey,
                                                        peer.keyId, peer.key, &peer.error));
        const auto ack = peer.receive("DeviceDataPacket/SetCurrentHostPacket");
        require(ack.payload == Bytes(4, '\0'), "repeated incoming handoff did not acknowledge the local slot");
        const auto expected = switchesBeforeReturn + "/dev/hidraw999:0\n";
        const auto deadline = Clock::now() + 3s;
        while (readFile(daemon.directory.path / "hid-switches") != expected && Clock::now() < deadline)
            std::this_thread::sleep_for(10ms);
        require(readFile(daemon.directory.path / "hid-switches") == expected,
                "incoming handoff lost local-return HID switching");
        switchesBeforeReturn = expected;
        peer.quiet(150);
    }
    std::ofstream(daemon.directory.path / "owner-host") << "0\n";
    const auto localOwner = flow::parseSetOwnerPayloadResult(peer.receive("GlobalDataPacket/SetOwnerPacket").payload);
    require(localOwner && localOwner.value().previousHostName == kRemoteHost && localOwner.value().previousOs == 1 &&
                localOwner.value().currentHostName == kLocalHost && localOwner.value().currentOs == 2,
            "mouse return did not publish the native previous/current owner and OS bytes");
    daemon.awaitStatus("flowOwnerHostHex=" + flow::bytesToHex(kLocalHost) + " flowOwnerOs=2 flowMouseLocal=1");
    peer.quiet(150);  // A stationary local mouse does not produce an owner packet storm.
}

void clipboardRoundTrip(Daemon& daemon, Peer& peer) {
    const std::string clipboardId = "0123456789abcdef0123456789abcdef";
    peer.send(
        flow::makeClipboardUpdateFrame(kRemoteHost, clipboardId, {"text/plain"}, peer.keyId, peer.key, &peer.error));
    const auto request = peer.receive("GlobalDataPacket/GetFormatDataPacket");
    flow::GetFormatDataPayload parsed;
    require(flow::parseGetFormatDataPayload(request.payload, &parsed), "clipboard request did not parse");
    require(parsed.clipboardId == clipboardId && parsed.formatName == "text/plain", "clipboard request changed");
    // Model the independently audited native GlobalData framing, not TCP
    // segmentation: the nested FARS is split over two separate encrypted frames.
    const auto inner = flow::makeFormatDataBody(kRemoteHost, clipboardId, parsed.requestId, "text/plain", "hello");
    auto sizeT = [](std::size_t value) {
        require(value < 16384, "synthetic fragment SizeT exceeds helper bound");
        if (value < 128)
            return Bytes(1, static_cast<char>((value << 1) | 1));
        const auto packed = (value << 2) | 2;
        return Bytes{static_cast<char>(packed & 0xff), static_cast<char>(packed >> 8)};
    };
    for (std::size_t index = 0; index < 2; ++index) {
        const auto split = inner.size() / 2;
        const auto chunk = index == 0 ? inner.substr(0, split) : inner.substr(split);
        const Bytes allocator = "DefaultAllocator";
        const Bytes payload = sizeT(kRemoteHost.size()) + kRemoteHost + sizeT(index + 1) + sizeT(2) + Bytes(1, '\x02') +
                              sizeT(chunk.size()) + sizeT(0) + sizeT(chunk.size()) + sizeT(allocator.size()) +
                              allocator + chunk;
        const Bytes klass = "GlobalDataPacket";
        const Bytes body =
            "FARS" + sizeT(klass.size()) + klass + Bytes("\x00\x01", 2) + sizeT(payload.size()) + payload;
        peer.send(flow::makeWrappedMarconiFrame(body, 15, peer.keyId, peer.key, &peer.error));
        if (index == 0) {
            peer.quiet(50);
            const auto incomplete = daemon.control("clipboard pull");
            require(incomplete.find("hex=68656c6c6f") == Bytes::npos, "partial GlobalData was dispatched");
        }
    }
    peer.quiet(150);
    const auto reply = daemon.control("clipboard pull text-offset=0 length=5");
    require(reply.find("hex=68656c6c6f") != Bytes::npos, "clipboard data did not reach host control state");

    // A native-shaped Windows descriptor response followed by two distinct
    // file ranges must work through each production session direction.
    const std::string fileClipboard = "windows-file-ranges";
    flow::FileDescriptor descriptor;
    descriptor.fileName = "synthetic.txt";
    descriptor.filePath = "C:\\synthetic.txt";
    descriptor.fileSize = flow::kDefaultClipboardRequestedCount + 1;
    peer.send(flow::makeClipboardUpdateFrame(kRemoteHost, fileClipboard, {"file"}, peer.keyId, peer.key, &peer.error));
    const auto descriptorRequest = peer.receive("GlobalDataPacket/GetFileDescriptorsPacket");
    const auto requested = flow::parseGetFileDescriptorsPayloadResult(descriptorRequest.payload);
    require(bool(requested), "file descriptor request malformed");
    const auto nativeDescriptors = flow::makeFileDescriptorsBody(
        kRemoteHost, fileClipboard, requested.value().requestId, {descriptor}, flow::ClipboardSenderOS::Windows);
    peer.send(flow::makeWrappedMarconiFrame(flow::makeGlobalDataBody(kRemoteHost, nativeDescriptors), 15, peer.keyId,
                                            peer.key, &peer.error));
    std::string previousId;
    for (std::uint64_t offset = 0; offset < descriptor.fileSize;) {
        const auto packet = peer.receive("GlobalDataPacket/GetFileDataPacket");
        const auto range = flow::parseGetFileDataPayloadResult(packet.payload);
        require(range && range.value().offset == offset && range.value().descriptor.fileSize == descriptor.fileSize &&
                    range.value().requestedCount ==
                        std::min<std::uint64_t>(flow::kDefaultClipboardRequestedCount, descriptor.fileSize - offset),
                "file range count was confused with full file size");
        require(range.value().requestId != previousId, "file continuation reused a request ID");
        previousId = range.value().requestId;
        const Bytes data(range.value().requestedCount, offset == 0 ? 'A' : 'Z');
        peer.send(flow::makeFileDataFrame(kRemoteHost, fileClipboard, previousId, descriptor.filePath, descriptor, data,
                                          offset, range.value().requestedCount, peer.keyId, peer.key, &peer.error));
        offset += data.size();
    }
    peer.quiet(150);
    require(daemon.control("clipboard pull file-index=0 offset=" +
                           std::to_string(flow::kDefaultClipboardRequestedCount) + " length=1")
                    .find("hex=5a") != Bytes::npos,
            "final file range did not reach control IPC");
    require(daemon.control("clipboard ack clipboardId=" + fileClipboard) == "ok clipboard acknowledged\n",
            "file transfer acknowledgement failed");

    // Exercise the real local file dispatcher (especially the outbound path)
    // and worker: only the requested four bytes are returned.
    const auto sourcePath = daemon.directory.path / "clipboard-source.txt";
    std::ofstream(sourcePath) << "0123456789";
    const auto advertised = daemon.control("clipboard format=file file-hex=" + flow::bytesToHex(sourcePath.string()));
    require(advertised.starts_with("ok ") && advertised.find("dataHex=") == Bytes::npos,
            "local file advertisement failed or leaked data");
    const auto updatePacket = peer.receive("GlobalDataPacket/ClipboardUpdatePacket");
    const auto update = flow::parseClipboardUpdatePayloadResult(updatePacket.payload);
    require(update && update.value().formats == std::vector<std::string>{"file"}, "local file routed as text");
    peer.send(flow::makeGetFileDescriptorsFrame(kRemoteHost, update.value().clipboardId, "local-descriptor", peer.keyId,
                                                peer.key, &peer.error));
    const auto localDescriptorsPacket = peer.receive("GlobalDataPacket/FileDescriptorsPacket");
    const auto localDescriptors = flow::parseFileDescriptorsPayloadResult(localDescriptorsPacket.payload);
    require(localDescriptors && localDescriptors.value().senderOS == flow::ClipboardSenderOS::Linux &&
                localDescriptors.value().descriptors.size() == 1,
            "Linux descriptor OS/count mismatch");
    const auto& localFile = localDescriptors.value().descriptors.front();
    peer.send(flow::makeGetFileDataFrame(kRemoteHost, update.value().clipboardId, "local-range", localFile.filePath,
                                         localFile, 3, 4, peer.keyId, peer.key, &peer.error));
    const auto dataPacket = peer.receive("GlobalDataPacket/FileDataPacket");
    const auto data = flow::parseFileDataPayloadResult(dataPacket.payload);
    require(data && data.value().offset == 3 && data.value().requestedCount == 4 && data.value().data == "3456",
            "background local file serving ignored requested range");
    require(daemon.control("status").find("connected=1") != Bytes::npos, "clipboard transfer blocked/broke status");

    // The real background worker/writer must emit multiple GlobalData frames,
    // not just TCP segments of an oversized unfragmented FileData response.
    Bytes largeSource(2 * 1024 * 1024 + 37, '\0');
    std::mt19937 random(0x464c4f57u);
    for (auto& byte : largeSource)
        byte = static_cast<char>(random() & 255);
    const auto largePath = daemon.directory.path / "clipboard-large.bin";
    {
        std::ofstream output(largePath, std::ios::binary);
        output.write(largeSource.data(), static_cast<std::streamsize>(largeSource.size()));
        require(bool(output), "cannot create fragmented clipboard fixture");
    }
    daemon.control("clipboard format=file file-hex=" + flow::bytesToHex(largePath.string()));
    const auto largeUpdate =
        flow::parseClipboardUpdatePayloadResult(peer.receive("GlobalDataPacket/ClipboardUpdatePacket").payload);
    require(bool(largeUpdate), "large clipboard advertisement malformed");
    peer.send(flow::makeGetFileDescriptorsFrame(kRemoteHost, largeUpdate.value().clipboardId, "large-descriptor",
                                                peer.keyId, peer.key, &peer.error));
    const auto largeDescriptors =
        flow::parseFileDescriptorsPayloadResult(peer.receive("GlobalDataPacket/FileDescriptorsPacket").payload);
    require(largeDescriptors && largeDescriptors.value().descriptors.size() == 1,
            "large local file descriptor missing");
    const auto& largeFile = largeDescriptors.value().descriptors.front();
    peer.send(flow::makeGetFileDataFrame(kRemoteHost, largeUpdate.value().clipboardId, "large-range",
                                         largeFile.filePath, largeFile, 0, largeSource.size(), peer.keyId, peer.key,
                                         &peer.error));
    flow::GlobalDataReassembler fragments;
    std::size_t fragmentCount = 0;
    for (;;) {
        require(fragmentCount < 4, "worker emitted too many GlobalData fragments");
        flow::Frame frame;
        Bytes plaintext;
        require(flow::parseMarconiFrame(peer.frame(), &frame, &peer.error) && frame.keyId == peer.keyId &&
                    flow::decryptAesGcm(frame, peer.key, &plaintext, &peer.error),
                "worker fragment decrypt failed");
        const auto packet = flow::parsePlaintextFarsPacket(plaintext);
        require(packet.parsed() && packet.klass() == "GlobalDataPacket", "worker fragment class wrong");
        auto assembled = fragments.accept(packet.payload());
        require(bool(assembled), "worker fragment envelope rejected");
        ++fragmentCount;
        if (fragmentCount == 1) {
            require(!assembled.value(), "large worker response was not fragmented");
            peer.send(flow::makeHeartbeatFrame(0, 17, peer.keyId, peer.key, &peer.error));
            require(daemon.control("status").find("connected=1") != Bytes::npos,
                    "fragmented send blocked control status");
        }
        if (assembled.value()) {
            require(assembled.value()->inner.klass == "FileDataPacket", "worker fragmented the wrong inner packet");
            const auto range = flow::parseFileDataPayloadResult(assembled.value()->inner.payload);
            require(range && range.value().requestId == "large-range" && range.value().offset == 0 &&
                        range.value().requestedCount == largeSource.size() && range.value().data == largeSource,
                    "worker fragmented response corrupted data or correlation");
            break;
        }
    }
    require(fragmentCount == 3, "worker did not apply the bounded 1-MiB sender policy");
    require(peer.receive("HeartbeatPacket").payload == heartbeatPayload(17),
            "heartbeat echo lost or interleaved inside the queued fragment bundle");
}

void inbound(const std::string& executable, bool peerRemoval) {
    Daemon daemon;
    auto reconnectListener = listenOn(daemon.remoteIp, kTunnelPort);
    daemon.start(executable, false);
    Peer peer(connectTo(daemon.localIp, kTunnelPort, daemon.remoteIp));
    require(peer.socket.get() >= 0, "cannot connect inbound peer");
    const auto start = Clock::now();
    peer.inboundHandshake();
    require(daemon.control("status").find("paired=0") != Bytes::npos, "DeviceConnect reported finalized pairing");
    require(readFile(daemon.state).find("confirmed=false") != Bytes::npos, "provisional state was not persisted");
    require(daemon.control("unpair", false).find("not fully paired") != Bytes::npos && fs::exists(daemon.state),
            "incomplete inbound unpair did not retain state");
    Bytes corrupt = flow::makeHeartbeatFrame(0, 99, peer.keyId, peer.key, &peer.error);
    require(!corrupt.empty(), "test corrupt heartbeat build failed");
    corrupt.back() ^= 1;  // Authentication failure must not consume the next valid frame.
    peer.send(corrupt + peer.settings());
    checkSettings(peer.receive("DeviceDataPacket/SettingsPacket"), 101);
    peer.receive("GlobalDataPacket/SetOwnerPacket");  // Positive local mouse, not a switch ACK.
    peer.quiet(150);
    if (peerRemoval) {
        peer.send(peer.removal());
        peer.closed();
        daemon.requireStateCleared();
        checkReconnectSuppressed(daemon, reconnectListener.get());
        return;
    }
    // A switch acknowledgement must not originate another owner claim.
    peer.send(flow::makeSetCurrentHostDeviceDataFrame(0, peer.bootstrapId, peer.bootstrapKey, peer.keyId, peer.key,
                                                      &peer.error));
    peer.quiet(100);
    const auto status = daemon.control("status");
    require(status.find("ready=1 paired=1") != Bytes::npos, "confirmed inbound session not ready: " + status);
    require(!readable(reconnectListener.get(), 0), "daemon initiated outbound while serving inbound");
    clipboardRoundTrip(daemon, peer);
    const auto heartbeat = peer.receive("HeartbeatPacket", 19000);
    const auto elapsed = Clock::now() - start;
    require(elapsed >= 14s && elapsed < 22s, "inbound idle heartbeat timing changed");
    const auto now =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    const auto receivedAt = heartbeatTimestamp(heartbeat.payload, 0);
    const auto sentAt = heartbeatTimestamp(heartbeat.payload, 8);
    require(sentAt >= static_cast<std::uint64_t>(now - 5) && sentAt <= static_cast<std::uint64_t>(now) &&
                receivedAt > 0 && receivedAt <= sentAt && sentAt - receivedAt < 30,
            "generated heartbeat timestamps are not session receive/send times");
    peer.send(flow::makeHeartbeatFrame(0, 7, peer.keyId, peer.key, &peer.error));
    require(peer.receive("HeartbeatPacket").payload == heartbeatPayload(7), "inbound heartbeat not echoed");
    ownershipRoundTrip(daemon, peer);
    peer.send(flow::makeInitiateFlowDeviceDataFrame(1, 0u, 0.5f, peer.bootstrapId, peer.bootstrapKey, peer.keyId,
                                                    peer.key, &peer.error));
    peer.receive("DeviceDataPacket/SetCurrentHostPacket");
    daemon.control("switch direction=0 pos=0.5 count=1");
    const auto switchPacket = peer.receive("DeviceDataPacket/InitiateFlowPacket");
    require(switchPacket.payload.size() == 8 && flow::readU32BeAt(switchPacket.payload, 0) == 0,
            "local switch request changed direction or payload shape");
    require(daemon.control("unpair").find("remote removal unconfirmed") != Bytes::npos,
            "local write was incorrectly reported as remote removal confirmation");
    const auto removed = peer.receive("DeviceDataPacket/SettingsPacket");
    const auto rows = flow::parseSettingsRows(removed.payload);
    require(flow::analyzeSettingsReplyPlan(rows, kLocalHost, 0, kRemoteHost, 1).action ==
                flow::SettingsReplyPlan::Action::RemoveFromFlow,
            "local unpair did not send removal Settings");
    require(flow::settingsCounterFromPayload(removed.payload, 0) == 101, "local removal counter changed");
    peer.closed();  // No owner, InitiateFlow, counter follow-up, or trailing frames.
    daemon.requireStateCleared();
    checkReconnectSuppressed(daemon, reconnectListener.get());
}

void outbound(const std::string& executable, const std::string& mode) {
    const bool vacantSlot = mode == "outbound-vacant-slot";
    const bool saved = mode == "outbound" || mode == "outbound-local-removal" || vacantSlot;
    const bool afterRemove = mode == "post-remove";
    const bool failStorage = mode == "persistence-failure";
    const bool fixedPeer = mode == "connect-fixed-peer";
    Daemon daemon;
    auto listener = listenOn(daemon.remoteIp, kTunnelPort);
    daemon.start(executable, !saved, saved, failStorage, false, !fixedPeer, fixedPeer);
    if (fixedPeer) {
        require(!readable(listener.get(), 250), "fixed target paired before explicit Connect");
        // The exact ordinary UI Connect command: no force-pair or control peer.
        daemon.control("advertise ms 30000");
    } else if (!saved)
        daemon.control("advertise ms=30000 peer=" + daemon.remoteIp + (afterRemove ? " pair after-remove" : " pair"));
    Peer peer(acceptPeer(listener.get()));
    peer.outboundHandshake(!saved && !afterRemove ? Peer::Startup::Fresh : Peer::Startup::Existing);
    if (saved) {
        require(daemon.control("status").find("paired=0") != Bytes::npos, "saved provisional session paired too early");
        require(daemon.control("unpair", false).find("not fully paired") != Bytes::npos && fs::exists(daemon.state),
                "incomplete outbound unpair did not retain state");
    }
    if (afterRemove) {
        // Characterizes an existing branch, not evidence for the unresolved
        // counter-based removal follow-up. This is a new pairing operation.
        checkSettings(peer.receive("DeviceDataPacket/SettingsPacket"), 1, false);
        const auto initiate = peer.receive("DeviceDataPacket/InitiateFlowPacket");
        require(initiate.payload.size() == 8, "post-remove pairing InitiateFlow shape changed");
    }
    peer.send(vacantSlot ? peer.vacantSlotSettings() : peer.settings());
    if (afterRemove) {
        peer.closed();  // Final confirmed rows are accepted without a Settings echo.
    } else {
        // Current outbound code echoes 100; the reference notes say counter+1.
        // Keep that discrepancy visible instead of fixing it during extraction.
        checkSettings(peer.receive("DeviceDataPacket/SettingsPacket"), 100);
    }
    if (!saved) {
        if (!afterRemove)
            peer.closed();
        const auto status = daemon.control("status");
        require(status.find(failStorage ? "paired=0" : "paired=1") != Bytes::npos,
                "pairing storage/finalization result changed: " + status);
        if (failStorage)
            require(!fs::exists(daemon.state), "failed storage unexpectedly created a peer file");
        else
            require(readFile(daemon.state).find("confirmed=true") != Bytes::npos, "final peer state missing");
        require(!readable(listener.get(), 1200), "no-reconnect pairing queued a second connection");
        return;
    }
    peer.receive("GlobalDataPacket/SetOwnerPacket");
    if (vacantSlot) {
        require(readFile(daemon.state).find("confirmed=true") != Bytes::npos,
                "vacant slot prevented provisional peer confirmation");
    }
    // Exact repeated inner payload: no reply burst.
    peer.send(vacantSlot ? peer.vacantSlotSettings() : peer.settings());
    peer.quiet(200);
    // Current saved-reconnect branch replies only once.
    peer.send(vacantSlot ? peer.vacantSlotSettings(101) : peer.settings(101));
    peer.quiet(200);
    peer.send(flow::makeGlobalSetOwnerFrame(kRemoteHost, flow::SetOwnerPayload{"", 0, kRemoteHost, 1}, peer.keyId,
                                            peer.key, &peer.error));
    peer.quiet(mode == "outbound" ? 16000 : 150);  // Outbound must not initiate heartbeats.
    peer.send(flow::makeHeartbeatFrame(0, 9, peer.keyId, peer.key, &peer.error));
    require(peer.receive("HeartbeatPacket").payload == heartbeatPayload(9), "outbound heartbeat not echoed");
    const auto status = daemon.control("status");
    require(status.find("ready=1 paired=1") != Bytes::npos, "saved session not finalized: " + status);
    ownershipRoundTrip(daemon, peer);
    clipboardRoundTrip(daemon, peer);
    if (mode == "outbound-local-removal") {
        require(daemon.control("unpair").find("remote removal unconfirmed") != Bytes::npos,
                "outbound local write was incorrectly reported as remote confirmation");
        const auto removed = peer.receive("DeviceDataPacket/SettingsPacket");
        require(flow::settingsCounterFromPayload(removed.payload, 0) == 102, "outbound removal counter changed");
        require(flow::analyzeSettingsReplyPlan(flow::parseSettingsRows(removed.payload), kLocalHost, 0, kRemoteHost, 1)
                        .action == flow::SettingsReplyPlan::Action::RemoveFromFlow,
                "outbound local unpair did not send removal Settings");
    } else {
        peer.send(peer.removal());
    }
    peer.closed();
    daemon.requireStateCleared();
    checkReconnectSuppressed(daemon, listener.get());
}

void readinessOrdering(const std::string& executable) {
    Daemon daemon;
    auto listener = listenOn(daemon.remoteIp, kTunnelPort);
    daemon.start(executable, false, true);
    Peer peer(acceptPeer(listener.get()));
    peer.outboundHandshake();
    peer.send(flow::makeHeartbeatFrame(0, 7, peer.keyId, peer.key, &peer.error));
    require(peer.receive("HeartbeatPacket").payload == heartbeatPayload(7), "provisional heartbeat was not echoed");
    daemon.awaitStatus("connected=1 ready=0 paired=0");
    peer.send(flow::makeGlobalSetOwnerFrame(kRemoteHost, flow::SetOwnerPayload{"", 0, kRemoteHost, 1}, peer.keyId,
                                            peer.key, &peer.error));
    peer.quiet(100);  // Native owner updates do not solicit a self-owner echo.
    daemon.awaitStatus("connected=1 ready=0 paired=0");
    daemon.control("unpair", false);
    peer.send(peer.vacantSlotSettings());
    checkSettings(peer.receive("DeviceDataPacket/SettingsPacket"), 100);
    peer.quiet(150);  // No owner reply is produced from a Settings refresh.
    // Preserve the existing saved-reconnect refresh boundary: confirmation does
    // not update control readiness until the next owner/heartbeat transition.
    daemon.awaitStatus("connected=1 ready=0 paired=1");
    peer.send(flow::makeHeartbeatFrame(0, 8, peer.keyId, peer.key, &peer.error));
    require(peer.receive("HeartbeatPacket").payload == heartbeatPayload(8), "confirmed heartbeat was not echoed");
    daemon.awaitStatus("connected=1 ready=1 paired=1");
    peer.send(peer.removal());
    peer.closed();
    daemon.requireStateCleared();
    checkReconnectSuppressed(daemon, listener.get());
}

void freshSettingsContinuation(const std::string& executable) {
    Daemon daemon;
    auto listener = listenOn(daemon.remoteIp, kTunnelPort);
    daemon.start(executable, false, false, false, false, false, true);
    const auto began = Clock::now();
    daemon.control("advertise ms 30000");
    Peer fresh(acceptPeer(listener.get()));
    fresh.outboundHandshake(Peer::Startup::Fresh);
    for (unsigned i = 0; i < 4; ++i) {
        fresh.send(flow::makeHeartbeatFrame(0, 20 + i, fresh.keyId, fresh.key, &fresh.error));
        require(fresh.receive("HeartbeatPacket").payload == heartbeatPayload(20 + i),
                "fresh startup stopped echoing heartbeats");
        daemon.awaitStatus("connected=1 ready=0 paired=0");
        fresh.quiet(14000);  // No additional Settings, owner or InitiateFlow after the single announcement.
    }
    fresh.closed();
    require(Clock::now() - began >= 55s && Clock::now() - began < 75s,
            "fresh Settings wait did not use its bounded startup window");
    require(readFile(daemon.state).find("confirmed=false") != Bytes::npos,
            "fresh timeout deleted or falsely confirmed the provisional candidate");
    Peer continuation(acceptPeer(listener.get()));
    continuation.outboundHandshake();
    const auto startupLog = readFile(daemon.directory.path / "peer.log");
    require(startupLog.find("retained unconfirmed candidate; queued one saved-peer continuation") != Bytes::npos &&
                startupLog.find("pairing outbound reached owner/heartbeat") == Bytes::npos,
            "heartbeat-only timeout bypassed the guarded provisional-continuation outcome");
    continuation.send(flow::makeHeartbeatFrame(0, 30, continuation.keyId, continuation.key, &continuation.error));
    require(continuation.receive("HeartbeatPacket").payload == heartbeatPayload(30),
            "continuation heartbeat was not echoed");
    daemon.awaitStatus("connected=1 ready=0 paired=0");
    continuation.send(continuation.vacantSlotSettings());
    checkSettings(continuation.receive("DeviceDataPacket/SettingsPacket"), 100);
    continuation.receive("GlobalDataPacket/SetOwnerPacket");
    continuation.send(flow::makeHeartbeatFrame(0, 31, continuation.keyId, continuation.key, &continuation.error));
    require(continuation.receive("HeartbeatPacket").payload == heartbeatPayload(31),
            "confirmed continuation heartbeat was not echoed");
    daemon.awaitStatus("connected=1 ready=1 paired=1");
    require(readFile(daemon.state).find("confirmed=true") != Bytes::npos && !readable(listener.get(), 100),
            "continuation did not confirm or queued another startup attempt");
    continuation.send(continuation.removal());
    continuation.closed();
    daemon.requireStateCleared();
    checkReconnectSuppressed(daemon, listener.get());
}

void freshVacantLocalRow(const std::string& executable) {
    for (const bool confirms : {false, true}) {
        Daemon daemon;
        auto listener = listenOn(daemon.remoteIp, kTunnelPort);
        daemon.start(executable, true, false, false, false, false, true);
        daemon.control("advertise ms 30000");
        Peer peer(acceptPeer(listener.get()));
        peer.outboundHandshake(Peer::Startup::Fresh);
        const auto original = peer.peerOnlySettings(16070);
        peer.send(original);
        checkSettings(peer.receive("DeviceDataPacket/SettingsPacket"), 16071);
        daemon.awaitStatus("connected=1 ready=0 paired=0");
        require(readFile(daemon.state).find("confirmed=false") != Bytes::npos &&
                    readFile(daemon.state).find("settingsCounter=16071") != Bytes::npos,
                "correction did not persist an unconfirmed newer revision");
        peer.send(original);
        peer.quiet(100);
        peer.send(flow::makeGlobalSetOwnerFrame(kRemoteHost, flow::SetOwnerPayload{"", 0, kRemoteHost, 1}, peer.keyId,
                                                peer.key, &peer.error));
        peer.send(flow::makeHeartbeatFrame(0, 32, peer.keyId, peer.key, &peer.error));
        require(peer.receive("HeartbeatPacket").payload == heartbeatPayload(32), "correction blocked heartbeat");
        daemon.awaitStatus("connected=1 ready=0 paired=0");
        if (confirms) {
            peer.send(peer.settings(16071));
            peer.closed();  // Matching rows finalize without a second correction.
            daemon.awaitStatus("connected=0 ready=0 paired=1");
            require(readFile(daemon.state).find("confirmed=true") != Bytes::npos,
                    "peer confirmation after correction was not persisted");
        } else {
            peer.socket.reset();  // Remote EOF after Settings/owner/heartbeat, not a no-Settings timeout.
            daemon.awaitStatus("connected=0 ready=0 paired=0");
            const auto status = daemon.control("status");
            require(status.find("advertising=0 pairing=0") != Bytes::npos && !fs::exists(daemon.state) &&
                        !fs::exists(daemon.state.string() + ".last"),
                    "unconfirmed correction/EOF retained or falsely finalized partial pairing");
            const auto log = readFile(daemon.directory.path / "peer.log");
            require(log.find("queued one saved-peer continuation") == Bytes::npos &&
                        log.find("pairing outbound reached owner/heartbeat") == Bytes::npos,
                    "received-Settings EOF was classified as startup recovery or completed handoff");
        }
        require(!readable(listener.get(), 1200), "correction queued an extra pairing attempt");
    }
}

void deviceSettingsHistory(const std::string& executable, bool offlineUnpair = false) {
    Daemon daemon;
    const auto config = daemon.directory.path / "config/logi-flow-cli";
    fs::create_directories(config);
    // Stable full physical identity, with the same wire suffix as this test's
    // existing codec. HID is stubbed; no device is opened by the fixture.
    std::ofstream(config / "settings.conf")
        << "flowDevicePath=/dev/hidraw999\n"
           "flowDeviceUniq=01:02:4c:47:74:93\nflowDeviceVendorId=1133\nflowDeviceProductId=45108\n"
           "flowDeviceLastKnownFlowChannel=0\n";
    auto listener = listenOn(daemon.remoteIp, kTunnelPort);
    daemon.start(executable, false, true);
    {
        Peer paired(acceptPeer(listener.get()));
        paired.outboundHandshake();
        paired.send(paired.settings(100));
        checkSettings(paired.receive("DeviceDataPacket/SettingsPacket"), 100);
        paired.receive("GlobalDataPacket/SetOwnerPacket");
        paired.send(flow::makeHeartbeatFrame(0, 40, paired.keyId, paired.key, &paired.error));
        require(paired.receive("HeartbeatPacket").payload == heartbeatPayload(40), "history session heartbeat failed");
        daemon.awaitStatus("connected=1 ready=1 paired=1");
        if (offlineUnpair) {
            daemon.stop();
            paired.closed();
            daemon.start(executable, true, false, false, false, false);
            daemon.awaitStatus("connected=0 ready=0 paired=1");
            daemon.control("unpair");
            daemon.control("unpair");  // Explicit offline reset is idempotent.
            require(!readable(listener.get(), 150), "offline unpair initiated a connection");
        } else {
            require(daemon.control("unpair").find("remote removal unconfirmed") != Bytes::npos,
                    "retained Settings was confused with remote removal confirmation");
            const auto removal = paired.receive("DeviceDataPacket/SettingsPacket");
            const auto removed =
                flow::ProtocolContext::create(flow::legacyIdentitySnapshot()).value().settings(removal.payload).value();
            require(removed.counter == 101 && !removed.keyboardIdentity && !removed.preferences.keyboardLink &&
                        std::count_if(removed.rows.begin(), removed.rows.end(),
                                      [](const auto& row) { return row.hostName == "--remove-from-flow"; }) == 2,
                    "unpair changed the native removal revision/topology");
            paired.closed();
        }
    }
    daemon.requireStateCleared();
    require(fs::exists(daemon.state.string() + ".device-settings"), "unpair lost per-device Settings storage");
    daemon.stop();
    daemon.start(executable, true, false, false, false, false, true);
    daemon.awaitStatus("connected=0 ready=0 paired=0");
    require(!fs::exists(daemon.state) && !fs::exists(daemon.state.string() + ".last") && !readable(listener.get(), 150),
            "device history recreated peer state or initiated reconnect");
    daemon.control("advertise ms 30000");
    Peer fresh(acceptPeer(listener.get()));
    fresh.outboundHandshake(Peer::Startup::Fresh, 101);
    daemon.awaitStatus("connected=1 ready=0 paired=0");
    require(readFile(daemon.state).find("settingsCounter=0") != Bytes::npos &&
                readFile(daemon.state).find("confirmed=false") != Bytes::npos,
            "local retained revision became a peer acknowledgement");
    // The peer independently requires nonstale local history before responding.
    // Merely sending revision zero can no longer satisfy this scenario.
    fresh.send(fresh.settings(102));
    checkSettings(fresh.receive("DeviceDataPacket/SettingsPacket"), 102);
    fresh.closed();
    daemon.awaitStatus("connected=0 ready=0 paired=1");
    require(!readable(listener.get(), 1200), "history-based fresh pairing queued another connection");
}

void startupReconnect(const std::string& executable, const std::string& mode) {
    Daemon daemon;
    auto listener = listenOn(daemon.remoteIp, kTunnelPort);
    Fd discovery(socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0));
    require(discovery.get() >= 0, "startup discovery socket failed");
    const auto discoveryAddress = address(daemon.remoteIp, 59870);
    require(bind(discovery.get(), reinterpret_cast<const sockaddr*>(&discoveryAddress), sizeof(discoveryAddress)) == 0,
            "startup discovery bind failed");
    const bool noReconnect = mode == "startup-no-reconnect";
    const bool guarded = mode == "startup-remove-guard";
    const bool saved = mode != "startup-no-peer";
    if (guarded)
        std::ofstream(daemon.state.string() + ".remove-pending") << "removal guard fixture\n";
    // Exercise the actual daemon command's defaults, with no advertise command.
    daemon.start(executable, noReconnect, saved, false, true);
    if (noReconnect || guarded || !saved) {
        require(!readable(listener.get(), 1200), "suppressed startup initiated a Flow connection");
        require(!readable(discovery.get(), 0), "suppressed startup sent discovery presence");
        const auto status = daemon.control("status");
        require(status.find("connected=0 ready=0 paired=0") != Bytes::npos &&
                    status.find("advertising=0 pairing=0") != Bytes::npos,
                "suppressed startup advertised or finalized a peer: " + status);
        if (saved)
            require(readFile(daemon.state).find("confirmed=false") != Bytes::npos,
                    "suppressed startup altered saved peer confirmation");
        else
            require(!fs::exists(daemon.state), "startup without a peer created pairing state");
        return;
    }

    for (int attempt = 0; attempt < 2; ++attempt) {
        for (const auto* expected : {"InitiateDiscoveryPacket", "BeaconPacket"}) {
            require(readable(discovery.get(), 3000), "startup did not initiate directed discovery");
            char bytes[4096];
            const auto n = recv(discovery.get(), bytes, sizeof(bytes), 0);
            require(n > 0, "startup discovery receive failed");
            const auto observation = flow::parseDiscoveryDatagram(Bytes(bytes, static_cast<std::size_t>(n)),
                                                                  flow::hexToBytes(flow::kBootstrapKeyIdHex),
                                                                  flow::hexToBytes(flow::kBootstrapKeyHex));
            require(observation && observation->packetClass == expected && observation->flowChannel == 0,
                    "startup changed the existing directed presence sequence");
        }
        Peer peer(acceptPeer(listener.get()));
        peer.outboundHandshake();
        const auto initial = daemon.control("status");
        require(initial.find("ready=0") != Bytes::npos && initial.find("advertising=0 pairing=0") != Bytes::npos,
                "startup reconnect required pairing advertisement or reported premature readiness: " + initial);
        peer.send(peer.vacantSlotSettings());
        checkSettings(peer.receive("DeviceDataPacket/SettingsPacket"), 100);
        peer.receive("GlobalDataPacket/SetOwnerPacket");
        peer.send(flow::makeHeartbeatFrame(0, 9, peer.keyId, peer.key, &peer.error));
        require(peer.receive("HeartbeatPacket").payload == heartbeatPayload(9), "startup heartbeat was not echoed");
        const auto ready = daemon.awaitStatus("connected=1 ready=1 paired=1");
        require(ready.find("advertising=0 pairing=0") != Bytes::npos,
                "startup reconnect opened a pairing advertisement");
        require(readFile(daemon.state).find("confirmed=true") != Bytes::npos,
                "startup reconnect did not retain confirmed peer state");
        if (attempt == 0) {
            // Keep the confirmed snapshot, stop, and restart without an explicit
            // advertise command or rewriting the saved state.
            daemon.stop();
            peer.socket.reset();
            daemon.start(executable, false, false, false, true);
        } else {
            peer.send(peer.removal());
            peer.closed();
            daemon.requireStateCleared();
            checkReconnectSuppressed(daemon, listener.get());
        }
    }
}

Fd openFailureSession(Daemon& daemon, const std::string& executable, bool outboundDirection, int listener) {
    daemon.start(executable, !outboundDirection, outboundDirection);
    if (outboundDirection) {
        return acceptPeer(listener);
    }
    return connectTo(daemon.localIp, kTunnelPort, daemon.remoteIp);
}

void readyFailureSession(Daemon& daemon, Peer& peer, bool outboundDirection, bool shortWrite = false) {
    if (outboundDirection)
        peer.outboundHandshake();
    else
        peer.inboundHandshake();
    if (shortWrite)
        daemon.armFault("short\neintr\neagain\npass\n");
    peer.send(peer.settings());
    checkSettings(peer.receive("DeviceDataPacket/SettingsPacket"), outboundDirection ? 100 : 101);
    if (outboundDirection) {
        peer.receive("GlobalDataPacket/SetOwnerPacket");
        peer.send(flow::makeGlobalSetOwnerFrame(kRemoteHost, flow::SetOwnerPayload{"", 0, kRemoteHost, 1}, peer.keyId,
                                                peer.key, &peer.error));
    } else {
        peer.send(flow::makeSetCurrentHostDeviceDataFrame(0, peer.bootstrapId, peer.bootstrapKey, peer.keyId, peer.key,
                                                          &peer.error));
        peer.receive("GlobalDataPacket/SetOwnerPacket");
    }
    daemon.awaitStatus("connected=1 ready=1 paired=1");
    if (shortWrite)
        daemon.requireFaultTrace("short\nshort-result=17\neintr\neagain\npass\n");
}

void writeFailures(const std::string& executable, bool outboundDirection) {
    for (const auto& fault : {std::string("short\nepipe\n"), std::string("timeout\n"), std::string("zero\n")}) {
        Daemon daemon;
        auto listener = listenOn(daemon.remoteIp, kTunnelPort);
        Peer peer(openFailureSession(daemon, executable, outboundDirection, listener.get()));
        readyFailureSession(daemon, peer, outboundDirection, true);
        const auto saved = readFile(daemon.state);
        const auto lastSaved = readFile(daemon.state.string() + ".last");
        require(!saved.empty() && !lastSaved.empty(), "ready session is missing saved snapshots");
        daemon.armFault(fault);
        require(daemon.control("unpair", false).find("failed to send Flow removal command") != Bytes::npos,
                "failed write was reported as successful unpair");
        if (fault.starts_with("short")) {
            require(peer.readPrefix(17) == peer.keyId.substr(0, 17), "short write did not advance the frame prefix");
            daemon.requireFaultTrace("short\nshort-result=17\nepipe\n");
        } else {
            daemon.requireFaultTrace(fault == "timeout\n" ? "timeout\nwritable-timeout\n" : "zero\n");
        }
        // Deliberate correction: never continue an encrypted stream after a
        // failed/partial write. Keep saved pairing, but require a new session.
        peer.closed();
        daemon.awaitStatus("ready=0 paired=1");
        require(readFile(daemon.state) == saved && readFile(daemon.state.string() + ".last") == lastSaved,
                "failed unpair changed persisted snapshots");
        require(!fs::exists(daemon.state.string() + ".remove-pending"), "failed unpair started a removal guard");
    }
}

void settingsWriteFailure(const std::string& executable, bool outboundDirection, bool alreadyConfirmed = false) {
    Daemon daemon;
    // Fresh outbound mode returns to the pairing cleanup path, not the saved
    // reconnect branch (which has different owner/write-failure behavior).
    if (alreadyConfirmed)
        daemon.writeSavedPeer(true);
    daemon.start(executable, true);
    if (outboundDirection) {
        auto listener = listenOn(daemon.remoteIp, kTunnelPort);
        daemon.control("advertise pair ms=30000 peer=" + daemon.remoteIp);
        Peer peer(acceptPeer(listener.get()));
        peer.outboundHandshake(Peer::Startup::Fresh);
        daemon.armFault("epipe\n");
        peer.send(peer.settings());
        peer.closed();
        daemon.requireFaultTrace("epipe\n");
        require(daemon.awaitStatus("ready=0 paired=0").find("paired=0") != Bytes::npos,
                "failed outbound Settings write reported finalized pairing");
        require(readFile(daemon.state).find("confirmed=true") == Bytes::npos,
                "failed outbound Settings write confirmed provisional state");
        daemon.control("unpair");
        daemon.requireStateCleared();
        checkReconnectSuppressed(daemon, listener.get());
    } else {
        // No listener on the remote tunnel: current post-inbound follow-up
        // connect fails immediately rather than creating an unserviced session.
        Peer peer(connectTo(daemon.localIp, kTunnelPort, daemon.remoteIp));
        peer.inboundHandshake();
        daemon.armFault("epipe\n");
        peer.send(peer.settings());
        peer.closed();
        daemon.requireFaultTrace("epipe\n");
        daemon.awaitStatus(alreadyConfirmed ? "connected=0 ready=0 paired=1" : "connected=0 ready=0 paired=0");
        require(readFile(daemon.state).find(alreadyConfirmed ? "confirmed=true" : "confirmed=false") != Bytes::npos,
                "failed inbound Settings reply changed previous pairing confirmation");
        // Intentional persistence correction: confirmation is published only
        // after a successful Settings reply and primary snapshot commit.
        daemon.control("unpair");
        daemon.requireStateCleared();
    }
}

struct BlockedSnapshot {
    fs::path path;
    fs::path backup;
    Bytes original;

    explicit BlockedSnapshot(fs::path target)
        : path(std::move(target)), backup(path.string() + ".preserved"), original(readFile(path)) {
        require(fs::is_regular_file(path) && !original.empty(), "snapshot fault fixture has no saved state");
        fs::rename(path, backup);
        fs::create_directory(path);
        std::ofstream(path / "marker") << "preserve blocker";
    }

    void requireUntouched() const {
        require(
            fs::is_directory(path) && readFile(path / "marker") == "preserve blocker" && readFile(backup) == original,
            "failed persistence changed the blocking directory or previous snapshot");
    }

    void restore() const {
        requireUntouched();
        fs::remove(path / "marker");
        fs::remove(path);  // Only the empty directory owned by this fault fixture.
        fs::rename(backup, path);
    }
};

void savedConfirmationPersistenceFailure(const std::string& executable) {
    Daemon daemon;
    auto listener = listenOn(daemon.remoteIp, kTunnelPort);
    daemon.start(executable, false, true);
    Peer peer(acceptPeer(listener.get()));
    peer.outboundHandshake();
    daemon.awaitStatus("sessionFrames=1");
    BlockedSnapshot blocked(daemon.state);
    const auto mirror = readFile(daemon.state.string() + ".last");
    peer.send(peer.settings());
    checkSettings(peer.receive("DeviceDataPacket/SettingsPacket"), 100);
    peer.quiet(100);  // Mouse ownership is not advertised before pairing confirmation is persisted.
    peer.send(flow::makeHeartbeatFrame(0, 9, peer.keyId, peer.key, &peer.error));
    require(peer.receive("HeartbeatPacket").payload == heartbeatPayload(9), "storage failure stopped heartbeat echo");
    daemon.awaitStatus("connected=1 ready=0 paired=0");
    daemon.control("unpair", false);
    blocked.requireUntouched();
    require(readFile(daemon.state.string() + ".last") == mirror,
            "failed primary confirmation changed diagnostic mirror");
    require(readFile(daemon.directory.path / "peer.log").find("failed to save peer state") != Bytes::npos,
            "failed primary confirmation was not diagnosed");

    // Repair storage and retry only the local commit on a new confirmed update.
    // The Settings reply budget is exhausted. The delayed positive-mouse owner
    // announcement becomes eligible once confirmation can be persisted.
    blocked.restore();
    peer.send(peer.settings(101));
    peer.receive("GlobalDataPacket/SetOwnerPacket");
    peer.quiet(150);
    daemon.awaitStatus("connected=1 ready=0 paired=1");
    peer.send(flow::makeHeartbeatFrame(0, 10, peer.keyId, peer.key, &peer.error));
    peer.receive("HeartbeatPacket");
    daemon.awaitStatus("connected=1 ready=1 paired=1");
    require(readFile(daemon.state).find("confirmed=true") != Bytes::npos,
            "confirmed saved-peer update did not recover local persistence");
    // Restart without a forced re-pair to verify the recovered primary snapshot.
    daemon.stop();
    peer.socket.reset();
    daemon.start(executable, false);
    Peer recovered(acceptPeer(listener.get()));
    readyFailureSession(daemon, recovered, true);
    recovered.send(recovered.removal());
    recovered.closed();
    daemon.requireStateCleared();
    checkReconnectSuppressed(daemon, listener.get());
}

void confirmedPersistenceFailure(const std::string& executable, bool outboundDirection) {
    Daemon daemon;
    auto listener = listenOn(daemon.remoteIp, kTunnelPort);
    Peer peer(openFailureSession(daemon, executable, outboundDirection, listener.get()));
    readyFailureSession(daemon, peer, outboundDirection);
    BlockedSnapshot blocked(daemon.state);
    const auto mirror = readFile(daemon.state.string() + ".last");
    peer.send(peer.settings(101));
    peer.quiet(150);
    // Local transport state must advance even if the new snapshot cannot be
    // saved. Report the partial failure instead of pretending remote writes
    // were rolled back or reusing their counters.
    require(daemon.control("peer-disable", false).find("Settings sent but failed to persist") != Bytes::npos,
            "control reported complete success after failed Settings persistence");
    const auto disabled = peer.receive("DeviceDataPacket/SettingsPacket");
    require(flow::settingsCounterFromPayload(disabled.payload, 0) == 102, "failed save changed sent counter");
    require(daemon.control("status").find("enabled=false") != Bytes::npos,
            "failed save hid the successfully sent runtime setting");
    require(daemon.control("peer-enable", false).find("Settings sent but failed to persist") != Bytes::npos,
            "second failed control save was not reported");
    const auto enabled = peer.receive("DeviceDataPacket/SettingsPacket");
    require(flow::settingsCounterFromPayload(enabled.payload, 0) == 103,
            "partial-success control command reused its previous counter");
    peer.send(flow::makeHeartbeatFrame(0, 9, peer.keyId, peer.key, &peer.error));
    peer.receive("HeartbeatPacket");
    daemon.awaitStatus("connected=1 ready=1 paired=1");
    blocked.requireUntouched();
    require(readFile(daemon.state.string() + ".last") == mirror, "failed primary save changed mirror");
    require(readFile(daemon.directory.path / "peer.log").find("failed to save peer state") != Bytes::npos,
            "confirmed-session counter save failure was silent");
    blocked.restore();
    peer.send(peer.settings(104));
    peer.quiet(150);
    require(readFile(daemon.state).find("settingsCounter=104") != Bytes::npos &&
                readFile(daemon.state.string() + ".last").find("settingsCounter=104") != Bytes::npos,
            "snapshots did not recover after storage became writable");
    peer.send(peer.removal());
    peer.closed();
    daemon.requireStateCleared();
    checkReconnectSuppressed(daemon, listener.get());
}

void mirrorPersistenceFailure(const std::string& executable) {
    Daemon daemon;
    auto listener = listenOn(daemon.remoteIp, kTunnelPort);
    daemon.start(executable, false, true);
    Peer peer(acceptPeer(listener.get()));
    peer.outboundHandshake();
    daemon.awaitStatus("sessionFrames=1");
    BlockedSnapshot mirror(daemon.state.string() + ".last");
    peer.send(peer.settings());
    checkSettings(peer.receive("DeviceDataPacket/SettingsPacket"), 100);
    peer.receive("GlobalDataPacket/SetOwnerPacket");
    peer.send(flow::makeHeartbeatFrame(0, 9, peer.keyId, peer.key, &peer.error));
    peer.receive("HeartbeatPacket");
    daemon.awaitStatus("connected=1 ready=1 paired=1");
    require(readFile(daemon.state).find("confirmed=true") != Bytes::npos,
            "mirror-only failure vetoed a successful primary confirmation");
    mirror.requireUntouched();
    require(readFile(daemon.directory.path / "peer.log").find("diagnostic peer snapshot") != Bytes::npos,
            "mirror-only persistence failure was silent");
    mirror.restore();
    peer.send(peer.settings(101));
    peer.quiet(150);
    require(readFile(daemon.state.string() + ".last").find("confirmed=true") != Bytes::npos,
            "diagnostic snapshot did not recover");
    peer.send(peer.removal());
    peer.closed();
    daemon.requireStateCleared();
    checkReconnectSuppressed(daemon, listener.get());
}

void disconnectDuringPairing(const std::string& executable, bool outboundDirection) {
    Daemon daemon;
    if (outboundDirection) {
        auto listener = listenOn(daemon.remoteIp, kTunnelPort);
        daemon.start(executable, true);
        daemon.control("advertise pair ms=30000 peer=" + daemon.remoteIp);
        Peer peer(acceptPeer(listener.get()));
        peer.outboundHandshake(Peer::Startup::Fresh);
        daemon.awaitStatus("connected=1 ready=0 paired=0");
        peer.resetConnection();
        daemon.awaitStatus("connected=0 ready=0 paired=0");
        require(!fs::exists(daemon.state) && !fs::exists(daemon.state.string() + ".last"),
                "fresh outbound disconnect retained partial snapshots");
        require(!readable(listener.get(), 1200), "failed no-reconnect pairing queued another connection");
    } else {
        daemon.start(executable, true);
        Peer first(connectTo(daemon.localIp, kTunnelPort, daemon.remoteIp));
        first.inboundHandshake();
        const auto oldHeartbeat = flow::makeHeartbeatFrame(0, 11, first.keyId, first.key, &first.error);
        const auto oldKey = first.key;
        first.send(first.settings().substr(0, 17));
        first.resetConnection();
        daemon.awaitStatus("connected=0 ready=0 paired=0");
        require(readFile(daemon.state).find("confirmed=false") != Bytes::npos,
                "inbound disconnect changed provisional snapshot retention");
        Peer second(connectTo(daemon.localIp, kTunnelPort, daemon.remoteIp));
        second.inboundHandshake();
        // The negotiated identifier may repeat (current Hello templates do not
        // make it a session generation). Check the actual fresh key instead.
        require(second.key != oldKey, "new inbound session reused the old session key");
        second.send(oldHeartbeat + second.settings());
        checkSettings(second.receive("DeviceDataPacket/SettingsPacket"), 101);
        second.quiet(120);  // No echo of a heartbeat encrypted with the old key.
        second.send(second.removal());
        second.closed();
        daemon.requireStateCleared();
    }
}

void inboundPersistenceFailure(const std::string& executable) {
    Daemon daemon;
    daemon.start(executable, true, false, true);
    Peer peer(connectTo(daemon.localIp, kTunnelPort, daemon.remoteIp));
    peer.inboundHandshake();
    peer.send(peer.settings());
    checkSettings(peer.receive("DeviceDataPacket/SettingsPacket"), 101);
    peer.send(flow::makeSetCurrentHostDeviceDataFrame(0, peer.bootstrapId, peer.bootstrapKey, peer.keyId, peer.key,
                                                      &peer.error));
    peer.quiet(100);  // Unconfirmed Settings must not publish ownership.
    require(daemon.control("status").find("connected=1 ready=0 paired=0") != Bytes::npos,
            "inbound storage failure reported confirmed/ready pairing");
    daemon.control("unpair", false);
    peer.send(peer.removal());
    peer.closed();
    daemon.awaitStatus("connected=0 ready=0 paired=0");
    require(
        !fs::exists(daemon.state) && readFile(daemon.directory.path / "not-a-directory") == "storage failure fixture",
        "inbound storage failure changed the blocking file or created peer state");
    // Persisting the guard also fails, but its in-memory policy still rejects
    // stale inbound handshakes during this daemon lifetime.
    auto stale = connectTo(daemon.localIp, kTunnelPort, daemon.remoteIp);
    require(stale.get() >= 0 && readable(stale.get(), 3000), "failed guard persistence disabled in-memory suppression");
    char byte;
    require(recv(stale.get(), &byte, 1, 0) == 0, "stale inbound was not rejected after guard storage failure");
}

void adaptiveRetry(const std::string& executable, bool outboundDirection, const std::string& outcome) {
    Daemon daemon;
    auto listener = listenOn(daemon.remoteIp, kTunnelPort);
    Peer peer(openFailureSession(daemon, executable, outboundDirection, listener.get()));
    readyFailureSession(daemon, peer, outboundDirection);
    if (outcome != "retry")
        daemon.armFault("gate\n");
    daemon.control("switch direction=0 pos=0.5");  // Omitted count selects the existing adaptive path.
    const auto initial = peer.receive("DeviceDataPacket/InitiateFlowPacket");
    if (outcome == "retry") {
        const auto retry = peer.receive("DeviceDataPacket/InitiateFlowPacket");
        require(initial.payload == retry.payload, "adaptive retry changed the Flow command payload");
        peer.quiet(250);  // Exactly one existing retry, not a new retry policy.
    } else {
        daemon.awaitReadGate();
        std::this_thread::sleep_for(150ms);  // Ensure the existing nominal 75ms deadline has passed.
        if (outcome == "ack") {
            peer.send(flow::makeSetCurrentHostDeviceDataFrame(1, peer.bootstrapId, peer.bootstrapKey, peer.keyId,
                                                              peer.key, &peer.error));
        } else if (outcome == "reverse") {
            peer.send(flow::makeInitiateFlowDeviceDataFrame(1, 0u, 0.5f, peer.bootstrapId, peer.bootstrapKey,
                                                            peer.keyId, peer.key, &peer.error));
        } else {
            // Coalesce stale post-removal packets behind the removal frame.
            const auto staleConnect =
                outboundDirection
                    ? flow::makeServerConnectDeviceDataFrame(kRemoteHost, 1, peer.bootstrapId, peer.bootstrapKey,
                                                             peer.keyId, peer.key, &peer.error)
                    : flow::makeClientConnectDeviceDataFrame(kRemoteHost, 1, peer.bootstrapId, peer.bootstrapKey,
                                                             peer.keyId, peer.key, &peer.error);
            peer.send(peer.removal() + staleConnect + peer.settings(151));
        }
        daemon.releaseReadGate();
        if (outcome == "reverse") {
            peer.receive("DeviceDataPacket/SetCurrentHostPacket");
            peer.quiet(250);  // Reverse handoff cancels the overdue departure request.
        } else if (outcome == "ack") {
            peer.quiet(250);
            const auto status = daemon.control("status");
            require(status.find("peerFlow.ackSeq=1") != Bytes::npos, "switch acknowledgment was not processed");
        } else {
            peer.closed();  // No overdue retry or response to the stale buffered packets.
        }
        daemon.requireFaultTrace("gate\ngate-entered\ngate-released\n");
    }
    if (outcome != "remove") {
        peer.send(peer.removal());
        peer.closed();
    }
    daemon.requireStateCleared();
    checkReconnectSuppressed(daemon, listener.get());
}

void inputSafety(const std::string& executable) {
    Daemon daemon;
    daemon.start(executable, true, false, false, false, false);
    {
        Peer unknown(connectTo(daemon.localIp, kTunnelPort, daemon.remoteIp));
        unknown.closed();
        require(!fs::exists(daemon.state), "closed pairing gate accepted an unknown peer");
    }
    daemon.control("advertise ms=30000");
    for (const bool malformedHello : {true, false}) {
        Peer bad(connectTo(daemon.localIp, kTunnelPort, daemon.remoteIp));
        if (malformedHello) {
            const std::string klass = "ClientHelloPacket";
            const Bytes body = "FARS" + flow::encodeSizeT(klass.size()) + klass + Bytes("\0\1\1", 3);
            bad.send(flow::makeClientHelloFrame(body, bad.bootstrapId, bad.bootstrapKey));
        } else {
            Bytes hugeFrame(36, '\0');
            hugeFrame[32] = '\x7f';
            hugeFrame[33] = hugeFrame[34] = hugeFrame[35] = '\xff';
            bad.send(hugeFrame);
        }
        bad.closed();
        require(daemon.control("status").find("paired=0") != Bytes::npos,
                "bad input killed the daemon or persisted pairing");
    }
    Peer peer(connectTo(daemon.localIp, kTunnelPort, daemon.remoteIp));
    peer.inboundHandshake();
    peer.send(peer.settings());
    checkSettings(peer.receive("DeviceDataPacket/SettingsPacket"), 101);
    peer.receive("GlobalDataPacket/SetOwnerPacket");
    std::this_thread::sleep_for(1100ms);
    const auto receivedAfter =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    peer.send(flow::makeHeartbeatFrame(0, 77, peer.keyId, peer.key));
    peer.receive("HeartbeatPacket");
    const auto generated = peer.receive("HeartbeatPacket", 17000);
    require(heartbeatTimestamp(generated.payload, 0) >= static_cast<std::uint64_t>(receivedAfter),
            "generated heartbeat retained the bootstrap receive timestamp");
}

void scanTransition(const std::string& executable) {
    Daemon daemon;
    daemon.start(executable, true);
    auto scan = connectTo(daemon.localIp, kControlPort, daemon.remoteIp);
    require(scan.get() >= 0, "cannot open idle scan client");
    sendBytes(scan.get(), "scan passive timeout-ms=4000\n");
    require(daemon.control("status").find("connected=0") != Bytes::npos, "idle scan blocked status");
    Peer peer(connectTo(daemon.localIp, kTunnelPort, daemon.remoteIp));
    readyFailureSession(daemon, peer, false);
    require(readable(scan.get(), 5500), "pending scan was lost on inbound-session entry");
    std::array<char, 4096> response{};
    const auto size = recv(scan.get(), response.data(), response.size(), 0);
    require(size > 0 && Bytes(response.data(), static_cast<std::size_t>(size)).starts_with("ok"),
            "scan client was closed during session transition");
}

void scanResponsiveness(const std::string& executable, bool outboundDirection) {
    Daemon daemon;
    auto listener = listenOn(daemon.remoteIp, kTunnelPort);
    Peer peer(openFailureSession(daemon, executable, outboundDirection, listener.get()));
    readyFailureSession(daemon, peer, outboundDirection);
    auto scan = connectTo(daemon.localIp, kControlPort, daemon.remoteIp);
    require(scan.get() >= 0, "cannot open scan control client");
    sendBytes(scan.get(), "scan passive timeout-ms=4000\n");
    // A status response proves the scan command has had a dispatch turn.
    const auto began = Clock::now();
    require(daemon.control("status").find("connected=1") != Bytes::npos, "scan disconnected the session");
    peer.send(flow::makeHeartbeatFrame(0, 71, peer.keyId, peer.key, &peer.error));
    require(peer.receive("HeartbeatPacket", 1500).payload == heartbeatPayload(71), "scan blocked heartbeat echo");
    require(Clock::now() - began < 2500ms, "scan blocked control/session servicing");
    require(!readable(scan.get(), 0), "scan completed before its deadline");
    require(readable(scan.get(), 5500), "scan never returned");
    std::array<char, 4096> response{};
    const auto size = recv(scan.get(), response.data(), response.size(), 0);
    require(size > 0 && Bytes(response.data(), static_cast<std::size_t>(size)).starts_with("ok"),
            "scan failed after collection deadline");
    require(daemon.control("status").find("ready=1") != Bytes::npos, "scan broke session readiness");
}

void hidControlSafety(const std::string& executable, bool outboundDirection) {
    Daemon daemon;
    auto listener = listenOn(daemon.remoteIp, kTunnelPort);
    Peer peer(openFailureSession(daemon, executable, outboundDirection, listener.get()));
    readyFailureSession(daemon, peer, outboundDirection);
    require(daemon.control("service-disable").find("flowEnabled=0") != Bytes::npos,
            "service-disable alias was not implemented");
    daemon.control("switch direction=1", false);
    peer.quiet(100);
    require(daemon.control("status").find("flowEnabled=0") != Bytes::npos, "paused service status was lost");
    daemon.control("enable");
    for (const std::string mode : {"peer-disable", "peer-enable"}) {
        daemon.control(mode);
        const auto rows = flow::parseSettingsRows(peer.receive("DeviceDataPacket/SettingsPacket").payload);
        const auto row =
            std::find_if(rows.begin(), rows.end(), [](const auto& r) { return r.hostName == kRemoteHost; });
        require(row != rows.end() && bool(row->enabled) == (mode == "peer-enable"),
                "peer command did not update Settings");
    }
    const auto before = readFile(daemon.directory.path / "hid-switches");
    for (const std::string option : {"no-hid", "hid-dry-run"}) {
        daemon.control("switch direction=1 count=1 " + option);
        peer.receive("DeviceDataPacket/InitiateFlowPacket");
        peer.send(
            flow::makeSetCurrentHostDeviceDataFrame(1, peer.bootstrapId, peer.bootstrapKey, peer.keyId, peer.key));
        peer.quiet(150);
        require(readFile(daemon.directory.path / "hid-switches") == before,
                "no-hid/dry-run wrote local HID on dispatch or acknowledgment");
    }
}

void keyboardIdentityAndRefresh(const std::string& executable) {
    Daemon daemon;
    std::ofstream(daemon.directory.path / "owner-host") << "-1\n";
    const auto config = daemon.directory.path / "config/logi-flow-cli";
    fs::create_directories(config);
    std::ofstream(config / "settings.conf") << "keyboardDevicePath=/dev/hidraw998\n"
                                               "keyboardDeviceUniq=01-02-03-04\nkeyboardDeviceLastKnownFlowChannel=0\n";
    auto listener = listenOn(daemon.remoteIp, kTunnelPort);
    daemon.start(executable, false, true);
    Peer peer(acceptPeer(listener.get()));
    peer.outboundHandshake();
    const auto identity = flow::hexToBytes("0012345601020304");
    flow::setConfiguredKeyboardIdentity(identity);
    const auto settings =
        flow::makeSettingsDeviceDataFrame(kRemoteHost, 1, 0, kLocalHost, 0, 0, 100, true, true, peer.bootstrapId,
                                          peer.bootstrapKey, {}, peer.keyId, peer.key);
    flow::setConfiguredKeyboardIdentity({});
    peer.send(settings);
    auto response = peer.receive("DeviceDataPacket/SettingsPacket");
    require(flow::parseSettingsKeyboardIdentity(response.payload) == identity,
            "configured keyboard did not learn the matching native protocol identity");
    require(readFile(config / "settings.conf").find("keyboardDeviceProtocolDeviceId=1193046") != Bytes::npos,
            "verified keyboard protocol identity was not persisted");
    peer.send(
        flow::makeGlobalSetOwnerFrame(kRemoteHost, flow::SetOwnerPayload{"", 0, kRemoteHost, 1}, peer.keyId, peer.key));
    daemon.awaitStatus("connected=1 ready=1 paired=1");
    daemon.control("refresh-devices");
    response = peer.receive("DeviceDataPacket/SettingsPacket");
    require(flow::parseSettingsKeyboardIdentity(response.payload) == identity,
            "device reload lost the verified identity");
    for (const auto& row : flow::parseSettingsRows(response.payload))
        if (row.hostName == kRemoteHost)
            require(row.keyboardChannel == 0, "refresh replaced explicit peer keyboard zero with the mouse slot");
    auto reloadedSettings = readFile(config / "settings.conf");
    const std::string keyboardChannelSetting = "keyboardDeviceLastKnownFlowChannel=0";
    const auto channelOffset = reloadedSettings.find(keyboardChannelSetting);
    require(channelOffset != Bytes::npos, "keyboard fixture lost its saved local channel");
    reloadedSettings.replace(channelOffset, keyboardChannelSetting.size(), "keyboardDeviceLastKnownFlowChannel=2");
    std::ofstream(config / "settings.conf") << reloadedSettings;
    daemon.control("refresh-devices");
    response = peer.receive("DeviceDataPacket/SettingsPacket");
    const auto reloadedRows = flow::parseSettingsRows(response.payload);
    const auto localRow = std::find_if(reloadedRows.begin(), reloadedRows.end(),
                                       [](const auto& row) { return row.hostName == kLocalHost; });
    require(localRow != reloadedRows.end() && localRow->keyboardChannel == 2,
            "active session froze reloadable keyboard metadata in startup configuration");
    require(flow::parseSettingsKeyboardIdentity(response.payload) == identity,
            "keyboard channel reload lost the verified identity");
    flow::setConfiguredKeyboardIdentity(flow::hexToBytes("0065432104030201"));
    const auto mismatched =
        flow::makeSettingsDeviceDataFrame(kRemoteHost, 1, 0, kLocalHost, 0, 0, 102, true, true, peer.bootstrapId,
                                          peer.bootstrapKey, {}, peer.keyId, peer.key);
    flow::setConfiguredKeyboardIdentity({});
    peer.send(mismatched);
    peer.quiet(100);
    require(readFile(config / "settings.conf").find("keyboardDeviceProtocolDeviceId=1193046") != Bytes::npos,
            "a different native keyboard serial overwrote the configured identity");
}
}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 3, "usage: session-test TEST-PEER-EXECUTABLE SCENARIO");
        const std::string scenario = argv[2];
        if (scenario == "input-safety")
            inputSafety(argv[1]);
        else if (scenario == "keyboard-identity-refresh")
            keyboardIdentityAndRefresh(argv[1]);
        else if (scenario == "scan-transition")
            scanTransition(argv[1]);
        else if (scenario.starts_with("scan-"))
            scanResponsiveness(argv[1], scenario == "scan-outbound");
        else if (scenario.starts_with("hid-control-"))
            hidControlSafety(argv[1], scenario == "hid-control-outbound");
        else if (scenario.starts_with("failure-")) {
            const bool outboundDirection = scenario.starts_with("failure-outbound-");
            if (scenario == "failure-outbound-saved-persistence")
                savedConfirmationPersistenceFailure(argv[1]);
            else if (scenario.ends_with("-confirmed-persistence"))
                confirmedPersistenceFailure(argv[1], outboundDirection);
            else if (scenario == "failure-outbound-mirror-persistence")
                mirrorPersistenceFailure(argv[1]);
            else if (scenario == "failure-inbound-confirmed-settings")
                settingsWriteFailure(argv[1], false, true);
            else if (scenario.ends_with("-writes"))
                writeFailures(argv[1], outboundDirection);
            else if (scenario.ends_with("-settings"))
                settingsWriteFailure(argv[1], outboundDirection);
            else if (scenario.ends_with("-disconnect"))
                disconnectDuringPairing(argv[1], outboundDirection);
            else if (scenario == "failure-inbound-persistence")
                inboundPersistenceFailure(argv[1]);
            else if (scenario.ends_with("-retry"))
                adaptiveRetry(argv[1], outboundDirection, "retry");
            else if (scenario.ends_with("-ack-cancels"))
                adaptiveRetry(argv[1], outboundDirection, "ack");
            else if (scenario.ends_with("-reverse-cancels"))
                adaptiveRetry(argv[1], outboundDirection, "reverse");
            else if (scenario.ends_with("-remove-cancels"))
                adaptiveRetry(argv[1], outboundDirection, "remove");
            else
                throw std::runtime_error("unknown failure scenario: " + scenario);
        } else if (scenario == "fresh-settings-continuation")
            freshSettingsContinuation(argv[1]);
        else if (scenario == "fresh-vacant-local-row")
            freshVacantLocalRow(argv[1]);
        else if (scenario == "device-settings-history")
            deviceSettingsHistory(argv[1]);
        else if (scenario == "device-settings-offline-unpair")
            deviceSettingsHistory(argv[1], true);
        else if (scenario == "readiness-ordering")
            readinessOrdering(argv[1]);
        else if (scenario.starts_with("startup-"))
            startupReconnect(argv[1], scenario);
        else if (scenario.starts_with("inbound"))
            inbound(argv[1], std::string(argv[2]) == "inbound-peer-removal");
        else
            outbound(argv[1], argv[2]);
        std::cout << argv[2] << " session characterization passed\n";
    } catch (const std::exception& error) {
        std::cerr << "session characterization failed: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
