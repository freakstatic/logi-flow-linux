#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/CliControlProtocol.hpp"
#include "logi/flow/cli/ControlClipboardPull.hpp"
#include "logi/flow/cli/LocalControlClient.hpp"

#include <arpa/inet.h>
#include <sys/socket.h>

#include <atomic>
#include <future>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <tuple>

namespace {
namespace cli = logi::flow::cli;
using namespace std::chrono_literals;

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

struct SocketPair {
    cli::UniqueFd reader, writer;
    SocketPair() {
        int sockets[2];
        require(socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) == 0, "socket pair failed");
        reader.reset(sockets[0]);
        writer.reset(sockets[1]);
    }
};

void responseFraming() {
    for (const auto& bytes :
         {cli::Bytes{}, cli::Bytes("partial"), cli::Bytes("ok\nignored\n"), cli::Bytes("ok\0binary\n", 10)}) {
        SocketPair pair;
        require(cli::writeAll(pair.writer.get(), bytes), "test response write failed");
        pair.writer.reset();
        const auto result = cli::readControlResponse(pair.reader.get(), 1000);
        const auto end = bytes.find('\n');
        require(result.complete() == !bytes.empty() &&
                    result.response == bytes.substr(0, end == cli::Bytes::npos ? end : end + 1),
                "first-line, binary or nonempty EOF policy changed");
    }
    for (const auto [size, newline, complete] :
         {std::tuple<std::size_t, bool, bool>{cli::kMaxControlLineBytes, true, true},
          {cli::kMaxControlLineBytes, false, false},
          {cli::kMaxControlLineBytes + 1, false, false}}) {
        SocketPair pair;
        cli::Bytes bytes(size, 'x');
        if (newline)
            bytes.back() = '\n';
        auto sender = std::async(std::launch::async, [&] { return cli::writeAll(pair.writer.get(), bytes, 1000); });
        const auto result = cli::readControlResponse(pair.reader.get(), 1000);
        require(sender.get(), "large test response write failed");
        // The oversized read may reject its final recv before appending it;
        // stream segmentation is not guaranteed to align with the cap.
        require(result.complete() == complete && result.response.size() <= cli::kMaxControlLineBytes &&
                    (size > cli::kMaxControlLineBytes || result.response.size() == cli::kMaxControlLineBytes),
                "response cap or maximum complete line changed");
    }
    SocketPair fragmented;
    auto sender = std::async(std::launch::async, [&] {
        if (!cli::writeAll(fragmented.writer.get(), "ok frag"))
            return false;
        std::this_thread::sleep_for(10ms);
        return cli::writeAll(fragmented.writer.get(), "mented\n");
    });
    const auto result = cli::readControlResponse(fragmented.reader.get(), 1000);
    require(sender.get() && result.complete() && result.response == "ok fragmented\n", "fragmented response lost data");

    SocketPair trickle;
    std::atomic<bool> stopTrickle{false};
    auto slow = std::async(std::launch::async, [&] {
        for (int i = 0; i < 100 && !stopTrickle.load(); ++i) {
            if (!cli::writeAll(trickle.writer.get(), "x"))
                return false;
            std::this_thread::sleep_for(10ms);
        }
        return true;
    });
    const auto start = cli::Clock::now();
    const auto timed = cli::readControlResponse(trickle.reader.get(), 40);
    const auto elapsed = cli::Clock::now() - start;
    stopTrickle.store(true);
    require(!timed.complete() && elapsed < 600ms && !timed.response.empty(),
            "trickle traffic restarted the total read deadline");
    require(slow.get(), "trickle sender failed");
    require(
        !cli::readControlResponse(-1, 100).complete() && !cli::readControlResponse(trickle.reader.get(), 0).complete(),
        "invalid fd/expired budget was accepted");
}

struct Listener {
    cli::UniqueFd fd{socket(AF_INET, SOCK_STREAM, 0)};
    int port = 0;
    Listener() {
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        require(fd && bind(fd.get(), reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0 &&
                    listen(fd.get(), 1) == 0,
                "ephemeral control listener failed");
        socklen_t size = sizeof(address);
        require(getsockname(fd.get(), reinterpret_cast<sockaddr*>(&address), &size) == 0, "listener address failed");
        port = ntohs(address.sin_port);
    }
    cli::UniqueFd acceptOne() {
        require(cli::fdReadable(fd.get(), 2000), "control client did not connect");
        cli::UniqueFd peer(accept(fd.get(), nullptr, nullptr));
        require(peer.valid(), "accept failed");
        return peer;
    }
};

void exchangesAndLifetime() {
    Listener listener;
    std::promise<bool> keptOpen;
    auto stillOpen = keptOpen.get_future();
    auto server = std::async(std::launch::async, [&] {
        auto peer = listener.acceptOne();
        const auto request = cli::readControlResponse(peer.get(), 1000);
        require(request.complete() && request.response == "status\n", "control request bytes changed");
        require(cli::writeAll(peer.get(), "ok status\n"), "fake control response failed");
        keptOpen.set_value(!cli::fdReadable(peer.get(), 20));
        require(cli::fdReadable(peer.get(), 1000), "client did not close with its owner");
        char byte;
        require(recv(peer.get(), &byte, 1, 0) == 0, "connection carried unexpected trailing data");
    });
    std::ostringstream diagnostics;
    {
        cli::LocalControlClient client("127.0.0.1", listener.port, {}, diagnostics);
        const auto result = client.exchange("status\n");
        require(result.complete() && result.response == "ok status\n" &&
                    stillOpen.wait_for(2s) == std::future_status::ready && stillOpen.get(),
                "exchange result lost data or closed its socket prematurely");
        client.reportFailure(result, diagnostics);
    }
    server.get();
    require(diagnostics.str().empty(), "successful exchange emitted a failure diagnostic");

    Listener reset;
    std::promise<void> closed;
    auto didClose = closed.get_future();
    auto resetter = std::async(std::launch::async, [&] {
        auto peer = reset.acceptOne();
        const linger resetNow{1, 0};
        require(setsockopt(peer.get(), SOL_SOCKET, SO_LINGER, &resetNow, sizeof(resetNow)) == 0, "RST setup failed");
        peer.reset();
        closed.set_value();
    });
    cli::LocalControlClient resetClient("127.0.0.1", reset.port, {}, diagnostics);
    require(didClose.wait_for(2s) == std::future_status::ready, "fake server did not reset the connection");
    didClose.get();
    const auto rejected = resetClient.exchange("status\n");
    // TCP may deliver the RST before send, or after local send acceptance.
    // Both phases must fail; asserting one phase makes this test racy.
    require(rejected.status == cli::ControlExchangeStatus::WriteFailed ||
                rejected.status == cli::ControlExchangeStatus::ReadFailed,
            "reset socket unexpectedly completed an exchange");
    resetClient.reportFailure(rejected, diagnostics);
    resetter.get();
    require(diagnostics.str() == (rejected.status == cli::ControlExchangeStatus::WriteFailed
                                      ? "failed to write control request\n"
                                      : "control command timed out or returned an oversized response\n"),
            "reset exchange failure diagnostic changed");
    diagnostics.str({});
    resetClient.reportFailure({cli::ControlExchangeStatus::WriteFailed, {}}, diagnostics);
    require(diagnostics.str() == "failed to write control request\n", "write failure diagnostic changed");

    Listener refused;
    refused.fd.reset();
    diagnostics.str({});
    cli::LocalControlClient noConnection("127.0.0.1", refused.port, {}, diagnostics);
    const auto failure = noConnection.exchange("status\n");
    require(failure.status == cli::ControlExchangeStatus::ConnectFailed, "connect failure was misclassified");
    noConnection.reportFailure(failure, diagnostics);
    require(diagnostics.str().find("failed to connect to control 127.0.0.1:" + std::to_string(refused.port) + ": ") !=
                std::string::npos,
            "connect failure lost endpoint diagnostics");
    diagnostics.str({});
    noConnection.reportFailure({cli::ControlExchangeStatus::ReadFailed, {}}, diagnostics);
    require(diagnostics.str() == "control command timed out or returned an oversized response\n",
            "read diagnostic changed");
}

struct OutputBuffer : std::stringbuf {
    bool flushed = false;
    bool fail = false;
    int sync() override {
        flushed = true;
        return fail ? -1 : 0;
    }
};

void clipboardPullWorkflow() {
    OutputBuffer buffer;
    std::ostream output(&buffer);
    std::ostringstream error;
    std::vector<cli::Bytes> requests;
    const auto textRequest = [&](const cli::Bytes& request, cli::Bytes* response) {
        requests.push_back(request);
        if (request.starts_with("clipboard ack")) {
            require(buffer.flushed &&
                        buffer.str() ==
                            "ok clipboard pending=1 type=text clipboardId=id format=text/plain hex=6162636465\n",
                    "clipboard was acknowledged before successful output/flush");
            *response = "ok clipboard acknowledged\n";
        } else {
            const auto fields = cli::parseControlFields(request);
            const auto offset = std::stoi(fields.at("text-offset"));
            const auto data = cli::Bytes("abcde").substr(offset, 2);
            *response = "ok type=text-chunk clipboardId=id offset=" + std::to_string(offset) +
                        " totalSize=5 hex=" + cli::bytesToHex(data) + "\n";
        }
        return true;
    };
    require(cli::commandClipboardPull("ok pending=1 type=text clipboardId=id totalSize=5 format=text/plain\n",
                                      textRequest, output, error) == 0 &&
                error.str().empty() &&
                requests == std::vector<cli::Bytes>{"clipboard pull text-offset=0 length=5\n",
                                                    "clipboard pull text-offset=2 length=3\n",
                                                    "clipboard pull text-offset=4 length=1\n",
                                                    "clipboard ack clipboardId=id\n"},
            "short text chunks changed offsets, request order or acknowledgement");

    requests.clear();
    buffer.str({});
    buffer.flushed = false;
    const auto fileRequest = [&](const cli::Bytes& request, cli::Bytes* response) {
        requests.push_back(request);
        if (request.starts_with("clipboard ack")) {
            require(buffer.flushed, "files were acknowledged before stdout flush");
            *response = "ok clipboard acknowledged\n";
        } else {
            const auto fields = cli::parseControlFields(request);
            const auto index = std::stoi(fields.at("file-index"));
            const auto offset = std::stoi(fields.at("offset"));
            const auto data = index == 0 ? cli::Bytes("abc") : cli::Bytes("de");
            *response = "ok type=file-chunk clipboardId=id offset=" + std::to_string(offset) +
                        " totalSize=" + std::to_string(data.size()) +
                        " hex=" + cli::bytesToHex(data.substr(offset, 2)) + "\n";
        }
        return true;
    };
    require(cli::commandClipboardPull("ok pending=1 type=file clipboardId=id ready=1 clipboardFileCount=3 "
                                      "clipboardFile0NameHex=61 clipboardFile0Size=3 clipboardFile1NameHex=62 "
                                      "clipboardFile1Size=0 clipboardFile2NameHex=63 clipboardFile2Size=2\n",
                                      fileRequest, output, error) == 0 &&
                buffer.str() ==
                    "ok clipboard pending=1 type=file clipboardId=id clipboardFileCount=3 clipboardFile0NameHex=61 "
                    "clipboardFile0Hex=616263 clipboardFile1NameHex=62 clipboardFile1Hex= clipboardFile2NameHex=63 "
                    "clipboardFile2Hex=6465\n" &&
                requests == std::vector<cli::Bytes>{"clipboard pull file-index=0 offset=0 length=3\n",
                                                    "clipboard pull file-index=0 offset=2 length=1\n",
                                                    "clipboard pull file-index=2 offset=0 length=2\n",
                                                    "clipboard ack clipboardId=id\n"},
            "file pull aggregation, empty files or request ordering changed");

    for (const auto* reply :
         {"error unavailable\n", "ok pending=0\n", "ok pending=1 type=file clipboardId=id ready=0\n"}) {
        buffer.str({});
        require(cli::commandClipboardPull(
                    reply, [](const auto&, auto*) -> bool { throw std::runtime_error("unexpected pull/ack"); }, output,
                    error) == (cli::startsWith(reply, "ok") ? 0 : 1) &&
                    buffer.str() == reply,
                "non-ready replies were not passed through");
    }
    for (const auto* chunk : {"ok type=text-chunk clipboardId=wrong offset=0 totalSize=3 hex=616263\n",
                              "ok type=text-chunk clipboardId=id offset=1 totalSize=3 hex=61\n",
                              "ok type=text-chunk clipboardId=id offset=0 totalSize=3 hex=\n"}) {
        buffer.str({});
        error.str({});
        int calls = 0;
        require(cli::commandClipboardPull(
                    "ok pending=1 type=text clipboardId=id totalSize=3\n",
                    [&](const auto&, auto* response) {
                        ++calls;
                        *response = chunk;
                        return true;
                    },
                    output, error) == 1 &&
                    calls == 1 && buffer.str().empty() && error.str() == "invalid clipboard chunk response\n",
                "invalid chunks produced partial output or acknowledgement");
    }
    buffer.str({});
    error.str({});
    buffer.fail = true;
    output.clear();
    int calls = 0;
    require(cli::commandClipboardPull(
                "ok pending=1 type=text clipboardId=id totalSize=0\n",
                [&](const auto&, auto*) {
                    ++calls;
                    return true;
                },
                output, error) == 1 &&
                calls == 0 && error.str() == "could not write clipboard data to stdout; update remains pending\n",
            "failed stdout flush still acknowledged clipboard data");
}

void clipboardErrorBoundaries() {
    const std::vector<std::pair<cli::Bytes, cli::Bytes>> cases{
        {"ok pending=1 type=text totalSize=3\n", "clipboard pull response omitted clipboardId\n"},
        {"ok pending=1 type=text clipboardId=id totalSize=-1\n", "invalid clipboard text size\n"},
        {"ok pending=1 type=file clipboardId=id ready=1 clipboardFileCount=129\n", "invalid clipboard file count\n"},
        {"ok pending=1 type=file clipboardId=id ready=1 clipboardFileCount=1\n",
         "clipboard file metadata omitted a filename\n"},
        {"ok pending=1 type=file clipboardId=id ready=1 clipboardFileCount=1 clipboardFile0NameHex=zz\n",
         "invalid clipboard filename encoding\n"},
        {"ok pending=1 type=file clipboardId=id ready=1 clipboardFileCount=1 clipboardFile0NameHex=61 "
         "clipboardFile0Size=-1\n",
         "clipboard file set exceeds size limit\n"},
        {"ok pending=1 type=unknown clipboardId=id\n", "unsupported clipboard pull response type: unknown\n"},
    };
    for (const auto& [reply, expected] : cases) {
        std::ostringstream output, error;
        int requests = 0;
        require(cli::commandClipboardPull(
                    reply,
                    [&](const auto&, auto*) {
                        ++requests;
                        return false;
                    },
                    output, error) == 1 &&
                    requests == 0 && output.str().empty() && error.str() == expected,
                "invalid metadata caused network effects or changed its diagnostic");
    }
    for (bool transportOk : {false, true}) {
        std::ostringstream output, error;
        int requests = 0;
        require(cli::commandClipboardPull(
                    "ok pending=1 type=text clipboardId=id totalSize=0\n",
                    [&](const auto& request, auto* response) {
                        ++requests;
                        require(request == "clipboard ack clipboardId=id\n" && !output.str().empty(),
                                "ACK preceded empty-text output");
                        *response = "error stale clipboard\n";
                        return transportOk;
                    },
                    output, error) == 1 &&
                    requests == 1 && output.str() == "ok clipboard pending=1 type=text clipboardId=id format= hex=\n" &&
                    error.str() == "clipboard data was retrieved but could not be acknowledged\n",
                "ACK failure lost completed stdout or the retrieval diagnostic");
    }
    std::ostringstream output, error;
    int requests = 0;
    require(cli::commandClipboardPull(
                "ok pending=1 type=text clipboardId=id totalSize=3\n",
                [&](const auto&, auto*) {
                    ++requests;
                    error << "transport failed\n";
                    return false;
                },
                output, error) == 1 &&
                requests == 1 && output.str().empty() && error.str() == "transport failed\n",
            "failed chunk transport was acknowledged or its diagnostic was duplicated");
}
}  // namespace

int main() {
    try {
        responseFraming();
        exchangesAndLifetime();
        clipboardPullWorkflow();
        clipboardErrorBoundaries();
    } catch (const std::exception& error) {
        std::cerr << "Local control client test failed: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
