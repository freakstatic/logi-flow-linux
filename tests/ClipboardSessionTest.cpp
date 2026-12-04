#include "logi/flow/cli/CliClipboard.hpp"
#include "logi/flow/cli/CliClipboardAdapter.hpp"
#include "logi/flow/cli/ClipboardSourceIdentity.hpp"
#include "logi/flow/cli/SocketUtil.hpp"
#include "logi/flow/lib/FlowProtocol.hpp"

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <future>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {
namespace cli = logi::flow::cli;
namespace flow = logi::flow::lib;
using flow::Bytes;

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

struct Packet {
    std::string klass;
    Bytes payload;
};

struct Session {
    cli::UniqueFd sender;
    cli::UniqueFd receiver;
    std::unique_ptr<cli::AsyncSessionWriter> writer;
    cli::ClipboardSyncState state;
    Bytes keyId = Bytes(32, 'I');
    Bytes key = Bytes(32, 'K');
    std::ostringstream out;
    std::ostringstream err;

    explicit Session(cli::AsyncSessionWriter::Limits limits = {}) {
        int pair[2];
        require(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) == 0, "socketpair failed");
        sender.reset(pair[0]);
        receiver.reset(pair[1]);
        writer = std::make_unique<cli::AsyncSessionWriter>(sender.get(), limits);
    }

    void inject(const Bytes& body) {
        std::string klass;
        Bytes payload;
        require(!body.empty() && flow::parseFarsPacket(body, &klass, &payload), "invalid synthetic body");
        require(cli::handleClipboardPacket(*writer, keyId, key, "local", state, klass, payload, out, err),
                "clipboard packet unrecognized");
    }

    void service() {
        require(cli::serviceClipboardSession(*writer, keyId, key, "local", state, err), "service failed");
    }

    Bytes drain() {
        Bytes bytes;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        do {
            require(writer->flush(), "writer flush failed");
            char buffer[16384];
            for (;;) {
                const auto count = recv(receiver.get(), buffer, sizeof(buffer), MSG_DONTWAIT);
                if (count < 0 && errno == EINTR)
                    continue;
                if (count <= 0)
                    break;
                bytes.append(buffer, static_cast<std::size_t>(count));
            }
        } while (writer->pending() && std::chrono::steady_clock::now() < deadline);
        require(!writer->pending(), "writer did not drain before the deadline");
        return bytes;
    }

    Packet decode(const Bytes& wire) const {
        flow::Frame frame;
        Bytes plaintext;
        require(!wire.empty() && flow::parseMarconiFrame(wire, &frame), "missing or invalid response frame");
        require(flow::decryptAesGcm(frame, key, &plaintext), "response decryption failed");
        auto offset = flow::plaintextPacketOffset(plaintext);
        Packet outer, inner;
        require(offset && flow::parseFarsPacket(plaintext.substr(*offset), &outer.klass, &outer.payload),
                "response FARS invalid");
        require(outer.klass == "GlobalDataPacket" &&
                    flow::parseGlobalDataPayload(outer.payload, &inner.klass, &inner.payload),
                "response is not clipboard GlobalData");
        return inner;
    }

    Packet receive() { return decode(drain()); }

    void update(const std::string& format = "text/plain", const std::string& clipboard = "clip") {
        inject(flow::makeClipboardUpdateBody("remote", clipboard, {format}));
        require(state.requestActive && !state.lastRequestedRemoteRequestId.empty(), "update did not start request");
    }

    void descriptors(const std::vector<flow::FileDescriptor>& descriptors) {
        inject(flow::makeFileDescriptorsBody("remote", "clip", state.lastRequestedRemoteRequestId, descriptors));
    }
};

flow::FileDescriptor file(std::string path, std::uint64_t size, bool posix = false) {
    flow::FileDescriptor descriptor;
    descriptor.fileName = "file.txt";
    descriptor.filePath = std::move(path);
    descriptor.fileSize = size;
    if (posix) {
        descriptor.fileSystem = flow::FileDescriptor::POSIX;
        descriptor.mode = S_IFREG | 0600;
        descriptor.creationTime = -1;
    }
    return descriptor;
}

void testTextCorrelationAndRetries() {
    Session session;
    session.update();
    auto first = session.receive();
    require(first.klass == "GetFormatDataPacket", "text update requested wrong packet");
    const auto originalId = session.state.lastRequestedRemoteRequestId;
    for (const auto& body :
         {flow::makeFormatDataBody("remote", "clip", "stale", "text/plain", "stale"),
          flow::makeFormatDataBody("other", "clip", originalId, "text/plain", "stale"),
          flow::makeFormatDataBody("remote", "other", originalId, "text/plain", "stale"),
          flow::makeFormatDataBody("remote", "clip", originalId, "text/plain;charset=utf-8", "stale")}) {
        session.inject(body);
        require(session.state.requestActive && !session.state.remotePending, "uncorrelated text accepted");
    }
    session.state.requestDeadline = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    session.service();
    session.receive();
    require(session.state.requestAttempts == 2 && session.state.lastRequestedRemoteRequestId != originalId,
            "retry did not use a fresh request ID");
    session.inject(flow::makeFormatDataBody("remote", "clip", originalId, "text/plain", "late"));
    require(!session.state.remotePending, "late text from previous attempt accepted");
    const auto currentId = session.state.lastRequestedRemoteRequestId;
    session.inject(flow::makeFormatDataBody("remote", "clip", currentId, "text/plain", "hello"));
    require(session.state.remotePending && session.state.remoteData == "hello" && !session.state.requestActive &&
                session.state.lastRequestedRemoteRequestId.empty(),
            "matching text not completed");
    session.inject(flow::makeFormatDataBody("remote", "clip", currentId, "text/plain", "duplicate"));
    session.inject(flow::makeClipboardUpdateBody("remote", "clip", {"text/plain"}));
    require(session.state.remoteData == "hello" && session.drain().empty(), "completed clipboard retriggered");

    session.update("text/plain", "clip2");
    session.receive();
    for (unsigned attempt = 2; attempt <= 3; ++attempt) {
        const auto previous = session.state.lastRequestedRemoteRequestId;
        session.state.requestDeadline = std::chrono::steady_clock::time_point{};
        session.service();
        session.receive();
        require(session.state.requestAttempts == attempt && session.state.lastRequestedRemoteRequestId != previous,
                "bounded retry ID or counter incorrect");
    }
    session.state.requestDeadline = {};
    session.service();
    require(!session.state.requestActive && session.drain().empty(), "request exceeded three attempts");
}

void testSequentialRangesAndStaleFiles() {
    Session session;
    session.update("file");
    session.receive();
    const auto descriptorId = session.state.lastRequestedRemoteRequestId;
    const auto large = file("C:\\large.txt", flow::kDefaultClipboardRequestedCount + 3);
    const auto empty = file("/empty", 0, true);
    const auto small = file("/small", 2, true);
    session.inject(flow::makeFileDescriptorsBody("remote", "clip", "stale", {large}));
    session.inject(flow::makeFileDescriptorsBody("other", "clip", descriptorId, {large}));
    require(session.state.remoteFiles.empty(), "stale descriptor response accepted");
    session.descriptors({large, empty, small});
    require(session.state.remoteFiles.size() == 3 && session.state.remoteFiles[1].complete,
            "empty/POSIX descriptor handling failed");
    auto packet = session.receive();
    auto request = flow::parseGetFileDataPayloadResult(packet.payload);
    require(packet.klass == "GetFileDataPacket" && request && request.value().offset == 0 &&
                request.value().requestedCount == flow::kDefaultClipboardRequestedCount &&
                request.value().descriptor.fileSize == large.fileSize,
            "first native range incorrect");
    require(session.drain().empty() && session.state.remoteFiles[2].requestId.empty(), "files requested concurrently");
    const auto firstId = request.value().requestId;
    session.inject(flow::makeFileDataBody("remote", "clip", "stale", large.filePath, large, "bad", 0, 3));
    session.inject(flow::makeFileDataBody("other", "clip", firstId, large.filePath, large, "bad", 0, 3));
    require(!session.state.remoteFiles[0].initialized, "stale file data initialized transfer");
    session.inject(flow::makeFileDataBody("remote", "clip", firstId, large.filePath, large,
                                          Bytes(flow::kDefaultClipboardRequestedCount, 'A'), 0,
                                          flow::kDefaultClipboardRequestedCount));
    packet = session.receive();
    request = flow::parseGetFileDataPayloadResult(packet.payload);
    require(request && request.value().requestId != firstId &&
                request.value().offset == flow::kDefaultClipboardRequestedCount &&
                request.value().requestedCount == 3 && session.state.remoteFiles[0].data.size() == large.fileSize,
            "continuation range used count as full allocation size");
    session.inject(flow::makeFileDataBody("remote", "clip", firstId, large.filePath, large, "bad", 0, 3));
    require(session.state.requestActive && session.drain().empty(), "duplicate range retriggered request");
    session.inject(flow::makeFileDescriptorsBody("remote", "clip", descriptorId, {large}));
    require(session.state.remoteFiles.size() == 3, "duplicate descriptors reset range transfer");
    const auto secondId = request.value().requestId;
    session.inject(flow::makeFileDataBody("remote", "clip", secondId, large.filePath, large, "BCD",
                                          flow::kDefaultClipboardRequestedCount, 3));
    packet = session.receive();
    request = flow::parseGetFileDataPayloadResult(packet.payload);
    require(request && request.value().filePath == small.filePath && request.value().requestedCount == 2,
            "did not advance sequentially past empty file");
    session.inject(
        flow::makeFileDataBody("remote", "clip", request.value().requestId, small.filePath, small, "OK", 0, 2));
    require(session.state.remoteFilePending && !session.state.requestActive && session.drain().empty() &&
                session.state.remoteFiles[0].data.substr(flow::kDefaultClipboardRequestedCount) == "BCD" &&
                session.state.remoteFiles[2].data == "OK",
            "file set not completed");
}

void testRejectedDescriptorSetsAndRanges() {
    const auto ordinary = file("C:\\same", 1);
    for (unsigned kind = 0; kind < 4; ++kind) {
        Session session;
        session.update("file");
        session.receive();
        auto other = file("C:\\other", 1);
        std::vector<flow::FileDescriptor> descriptors{ordinary, other};
        if (kind == 0)
            descriptors[1].filePath = ordinary.filePath;
        if (kind == 1)
            descriptors[1].entryType = flow::FileDescriptor::Folder;
        if (kind == 2) {
            descriptors[0].fileSize = flow::kMaxClipboardTransferSize;
            descriptors[1].fileSize = 1;
        }
        if (kind == 3)
            descriptors[1].entryType = flow::FileDescriptor::Link;
        session.descriptors(descriptors);
        require(!session.state.requestActive && session.state.remoteFiles.empty() && !session.state.remoteFilePending &&
                    session.drain().empty(),
                "unsupported descriptor set partially accepted");
    }
    for (unsigned kind = 0; kind < 4; ++kind) {
        Session session;
        session.update("file");
        session.receive();
        const auto descriptor = file("C:\\range", 4);
        session.descriptors({descriptor});
        session.receive();
        auto altered = descriptor;
        if (kind == 0)
            altered.lastWriteTime = 7;
        const auto offset = kind == 1 ? 1u : 0u;
        const auto count = kind == 2 ? 3u : 4u;
        const Bytes data(kind == 3 ? 2 : 3, 'X');
        session.inject(flow::makeFileDataBody("remote", "clip", session.state.lastRequestedRemoteRequestId,
                                              descriptor.filePath, altered, data, offset, count));
        require(!session.state.requestActive && session.state.remoteFiles.empty() && !session.state.remoteFilePending,
                "mismatching or short file range accepted");
    }
}

void testErrorsAndReset() {
    Session session;
    session.update();
    session.receive();
    flow::ErrorPayload error;
    error.hostName = "remote";
    error.clipboardId = "clip";
    error.requestId = "stale";
    error.errorCode = 123;
    error.message = "SECRET REMOTE ERROR";
    error.traceback.push_back({"SECRET PATH", "SECRET FUNCTION", 1, "SECRET BUILD"});
    session.inject(flow::makeErrorBody(error));
    require(session.state.requestActive, "uncorrelated Error canceled request");
    error.requestId = session.state.lastRequestedRemoteRequestId;
    session.inject(flow::makeErrorBody(error));
    require(!session.state.requestActive && session.state.lastRequestedRemoteRequestId.empty(),
            "Error left request outstanding");
    require(session.err.str().find("code=123") != std::string::npos &&
                session.err.str().find("SECRET") == std::string::npos,
            "Error log leaked raw remote text or missed structured code");
    session.inject(flow::makeClipboardUpdateBody("remote", "clip", {"text/plain"}));
    require(session.drain().empty(), "failed completed clipboard retriggered");
    session.state.rememberLocal("local-clip", "text/plain", "keep");
    cli::resetClipboardSession(session.state);
    require(session.state.lastRequestedRemoteClipboardId.empty() && session.state.localData == "keep",
            "reset retained correlation or lost local clipboard");
    session.update();
    session.receive();
}

void testReceiveDiagnosticsDoNotExposeClipboard() {
    Session session;
    session.inject(flow::makeClipboardUpdateBody("remote", "clip", {"file", "SECRET FORMAT"}));
    require(session.receive().klass == "GetFileDescriptorsPacket", "file update lost descriptor request");
    require(cli::handleClipboardPacket(*session.writer, session.keyId, session.key, "local", session.state,
                                       "FileDescriptorsPacket", "SECRET MALFORMED PAYLOAD", session.out, session.err),
            "malformed packet unrecognized");
    require(session.state.requestActive, "diagnostics changed malformed-response behavior");
    const auto request = session.state.lastRequestedRemoteRequestId;
    auto descriptor = file("C:\\SECRET PATH", 4);
    descriptor.fileName = "SECRET NAME";
    session.inject(flow::makeFileDescriptorsBody("SECRET HOST", "clip", request, {descriptor}));
    require(session.state.remoteFiles.empty(), "diagnostics changed response correlation");
    session.descriptors({descriptor});
    require(session.receive().klass == "GetFileDataPacket", "descriptor diagnostics lost file request");
    auto altered = descriptor;
    altered.lastWriteTime = 7;
    session.inject(flow::makeFileDataBody("remote", "clip", session.state.lastRequestedRemoteRequestId,
                                          descriptor.filePath, altered, "DATA", 0, 4));
    const auto trace = session.out.str();
    require(trace.find("stage=update formats=2 offersFile=1 selected=file") != std::string::npos &&
                trace.find("stage=request kind=file-descriptors attempt=1") != std::string::npos &&
                trace.find("stage=file-descriptors result=parse-rejected") != std::string::npos &&
                trace.find("result=correlation-or-state-mismatch") != std::string::npos &&
                trace.find("stage=file-descriptors result=accepted count=1 bytes=4") != std::string::npos &&
                trace.find("stage=request kind=file-data attempt=1 offset=0 count=4") != std::string::npos &&
                trace.find("stage=file-data result=range-rejected descriptorMatch=0") != std::string::npos,
            "receive diagnostic missed the failing stage");
    require(trace.find("SECRET") == std::string::npos && trace.find("DATA") == std::string::npos &&
                session.err.str().find("SECRET") == std::string::npos,
            "receive diagnostics exposed remote names, paths, formats or payloads");

    Session completed;
    completed.update("file");
    completed.receive();
    completed.descriptors({descriptor});
    completed.receive();
    completed.inject(flow::makeFileDataBody("remote", "clip", completed.state.lastRequestedRemoteRequestId,
                                            descriptor.filePath, descriptor, "DATA", 0, 4));
    require(completed.state.remoteFilePending &&
                completed.out.str().find("stage=files-ready count=1") != std::string::npos &&
                completed.out.str().find("stage=file-data result=accepted bytes=4 received=4 total=4") !=
                    std::string::npos &&
                completed.out.str().find("SECRET") == std::string::npos &&
                completed.out.str().find("DATA") == std::string::npos,
            "completion diagnostic changed transfer or exposed content");
}

struct TemporaryFile {
    std::string path;
    flow::FileDescriptor descriptor;
    TemporaryFile() {
        char name[] = "/tmp/opencode/clipboard-session-XXXXXX";
        cli::UniqueFd fd(mkstemp(name));
        require(static_cast<bool>(fd), "mkstemp failed");
        path = name;
        require(write(fd.get(), "0123456789", 10) == 10, "temporary file write failed");
        struct stat st{};
        require(fstat(fd.get(), &st) == 0, "temporary file stat failed");
        descriptor = file(path, 10, true);
        cli::rememberClipboardSource(descriptor, st);
    }
    ~TemporaryFile() { unlink(path.c_str()); }
};

Packet awaitWorkerResponse(Session& session) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline) {
        session.service();
        if (session.writer->pending() || cli::fdReadable(session.receiver.get(), 0))
            return session.receive();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    throw std::runtime_error("background response timed out");
}

void testBackgroundServingAndAdvertisementValidation() {
    Session session;
    TemporaryFile source;
    session.state.localClipboardId = "text";
    session.state.localData = "private";
    session.inject(flow::makeGetFormatDataBody("remote", "stale", "r", "text/plain"));
    session.inject(flow::makeGetFormatDataBody("remote", "text", "r", "text/plain;charset=utf-8"));
    session.inject(flow::makeGetFileDescriptorsBody("remote", "stale", "r"));
    require(session.drain().empty(), "unadvertised text/metadata disclosed");
    session.state.localFileClipboardId = "files";
    session.state.localFileDescriptors = {source.descriptor};
    session.inject(flow::makeGetFileDataBody("remote", "files", "range", source.path, source.descriptor, 3, 4));
    require(session.drain().empty(), "file response written by packet handler or worker");
    auto response = awaitWorkerResponse(session);
    auto parsed = flow::parseFileDataPayloadResult(response.payload);
    require(response.klass == "FileDataPacket" && parsed && parsed.value().requestId == "range" &&
                parsed.value().offset == 3 && parsed.value().requestedCount == 4 && parsed.value().data == "3456",
            "background worker did not serve exact bounded range");

    session.inject(flow::makeGetFileDataBody("remote", "files", "too-large", source.path, source.descriptor, 0,
                                             flow::kDefaultClipboardRequestedCount + 1));
    response = session.receive();
    require(response.klass == "ErrorPacket", "oversized requested range was not rejected");

    // A stale advertised identity must not read a replacement file, even with the same path/size.
    session.state.localFileDescriptors[0].sourceInode ^= 1;
    session.inject(flow::makeGetFileDataBody("remote", "files", "changed", source.path, source.descriptor, 0, 4));
    response = awaitWorkerResponse(session);
    auto failure = flow::parseErrorPayloadResult(response.payload);
    require(response.klass == "ErrorPacket" && failure && failure.value().requestId == "changed",
            "changed local file identity was served");
}

void testResetCancelsPreparedFrames() {
    Session session;
    session.state.fileWorker = std::make_shared<cli::ClipboardTaskWorker>();
    std::promise<void> release;
    auto gate = release.get_future().share();
    std::promise<void> entered;
    auto started = entered.get_future();
    require(session.state.fileWorker->submit([gate, &entered] {
        entered.set_value();
        gate.wait();
        return cli::ClipboardTaskWorker::Result{"stale encrypted frame", {}};
    }),
            "worker task rejected");
    started.wait();
    cli::resetClipboardSession(session.state);
    release.set_value();
    for (int i = 0; i < 20; ++i) {
        session.service();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    require(session.drain().empty(), "reset emitted a frame encrypted with stale session keys");
}

void testSameSizeEditRejectsRemainingRanges() {
    Session session;
    TemporaryFile source;
    session.state.localFileClipboardId = "files";
    session.state.localFileDescriptors = {source.descriptor};
    session.inject(flow::makeGetFileDataBody("remote", "files", "first", source.path, source.descriptor, 0, 5));
    require(awaitWorkerResponse(session).klass == "FileDataPacket", "initial source range failed");
    cli::UniqueFd fd(open(source.path.c_str(), O_WRONLY | O_CLOEXEC));
    require(fd && pwrite(fd.get(), "ABCDEFGHIJ", 10, 0) == 10, "synthetic same-size edit failed");
    // Force a distinct nanosecond mtime even on coarse/fast test filesystems.
    const timespec dates[2]{
        {0, UTIME_OMIT}, {source.descriptor.sourceMtimeSeconds, source.descriptor.sourceMtimeNanoseconds == 1 ? 2 : 1}};
    require(futimens(fd.get(), dates) == 0, "synthetic modification timestamp failed");
    session.inject(flow::makeGetFileDataBody("remote", "files", "second", source.path, source.descriptor, 5, 5));
    const auto response = awaitWorkerResponse(session);
    const auto error = flow::parseErrorPayloadResult(response.payload);
    require(response.klass == "ErrorPacket" && error && error.value().requestId == "second",
            "same-size source edit produced a mixed-version file");
}

template <typename Done>
void await(Done done) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    do {
        if (done())
            return;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < deadline);
    throw std::runtime_error("clipboard transport completion timed out");
}

void testExplicitAdvertisementsShareFifo() {
    TemporaryFile source;
    for (const bool files : {false, true}) {
        cli::AsyncSessionWriter::Limits limits;
        limits.flushOnEnqueue = false;
        Session session(limits);
        session.state.rememberLocal("previous", "text/plain", "old");
        session.state.localFileClipboardId = "previous-files";
        session.state.localFileDescriptors = {source.descriptor};
        require(session.writer->queueFrame("prefix"), "FIFO prefix rejected");
        std::string message;
        const auto result =
            files ? cli::sendClipboardFileControlFrames(*session.writer, session.keyId, session.key, "local",
                                                        session.state, {"file-hex=" + flow::bytesToHex(source.path)},
                                                        &message)
                  : cli::sendClipboardControlFrames(*session.writer, session.keyId, session.key, "local", session.state,
                                                    {"hex=68656c6c6f"}, &message);
        require(result.starts_with("ok ") && session.writer->pending(), "explicit advertisement was not accepted");
        const auto id = files ? session.state.localFileClipboardId : session.state.localClipboardId;
        require(id.starts_with("local") &&
                    (files ? session.state.localClipboardId.empty() && session.state.localFileDescriptors.size() == 1
                           : session.state.localData == "hello" && session.state.localFileClipboardId.empty() &&
                                 session.state.localFileDescriptors.empty()),
                "accepted queued advertisement did not commit the matching clipboard state");
        char byte;
        require(recv(session.receiver.get(), &byte, 1, MSG_DONTWAIT) < 0 && (errno == EAGAIN || errno == EWOULDBLOCK),
                "advertisement bypassed the session FIFO");
        require(session.writer->sendControlFrame("heartbeat"), "FIFO heartbeat rejected");
        const auto wire = session.drain();
        require(wire.starts_with("prefix") && wire.ends_with("heartbeat"), "advertisement reordered control frames");
        const auto packet = session.decode(wire.substr(6, wire.size() - 6 - 9));
        std::string host, clipboard;
        std::vector<std::string> formats;
        require(packet.klass == "ClipboardUpdatePacket" &&
                    flow::parseClipboardUpdatePayload(packet.payload, &host, &clipboard, &formats) && host == "local" &&
                    clipboard == id && formats == std::vector<std::string>{files ? "file" : "text/plain"},
                "explicit advertisement changed the encrypted clipboard update");
    }
}

void testExplicitAdvertisementFailureKeepsState() {
    TemporaryFile source;
    for (const bool files : {false, true}) {
        cli::AsyncSessionWriter::Limits limits;
        limits.maxQueuedBytes = 1;
        limits.flushOnEnqueue = false;
        Session session(limits);
        session.state.rememberLocal("previous", "text/plain", "keep");
        session.state.localFileClipboardId = "previous-files";
        session.state.localFileDescriptors = {source.descriptor};
        std::string message = "unchanged";
        const auto result =
            files ? cli::sendClipboardFileControlFrames(*session.writer, session.keyId, session.key, "local",
                                                        session.state, {"file-hex=" + flow::bytesToHex(source.path)},
                                                        &message)
                  : cli::sendClipboardControlFrames(*session.writer, session.keyId, session.key, "local", session.state,
                                                    {"hex=68656c6c6f"}, &message);
        require(result == "error ClipboardUpdate write failed\n" && session.writer->failed() &&
                    !session.writer->pending() && message == "unchanged",
                "advertisement failure was not reported");
        require(session.state.localClipboardId == "previous" && session.state.localFormat == "text/plain" &&
                    session.state.localData == "keep" && session.state.localFileClipboardId == "previous-files" &&
                    session.state.localFileDescriptors.size() == 1 &&
                    session.state.localFileDescriptors[0].filePath == source.path,
                "failed advertisement replaced the previous clipboard state");
        char byte;
        require(recv(session.receiver.get(), &byte, 1, MSG_DONTWAIT) == 0 && !session.writer->sendControlFrame("later"),
                "failed advertisement left the stream writable");
    }
}

void testPreparedFramesDoNotWaitForSlowReader() {
    Session session;
    const int bufferSize = 4096;
    require(setsockopt(session.sender.get(), SOL_SOCKET, SO_SNDBUF, &bufferSize, sizeof(bufferSize)) == 0,
            "cannot limit the test socket buffer");
    const Bytes prepared(1024 * 1024, 'F');
    session.state.fileWorker = std::make_shared<cli::ClipboardTaskWorker>();
    require(session.state.fileWorker->submit([prepared] { return cli::ClipboardTaskWorker::Result{prepared, {}}; }),
            "prepared frame task rejected");
    await([&] {
        const auto start = std::chrono::steady_clock::now();
        session.service();
        require(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(250),
                "clipboard service waited for the slow reader");
        return session.writer->pending();
    });
    require(session.writer->sendControlFrame("heartbeat"), "heartbeat behind prepared data rejected");
    require(session.drain() == prepared + "heartbeat", "prepared data and heartbeat did not share the FIFO");
}

void testExplicitPacketAndCompletionFailuresCloseSession() {
    {
        Session session;
        session.receiver.reset();
        session.inject(flow::makeClipboardUpdateBody("remote", "clip", {"text/plain"}));
        require(session.writer->failed() && session.state.clipboardSessionFailed && !session.state.requestActive &&
                    !cli::serviceClipboardSession(*session.writer, session.keyId, session.key, "local", session.state,
                                                  session.err),
                "clipboard request write failure did not end the session");
    }
    {
        cli::AsyncSessionWriter::Limits limits;
        limits.maxQueuedBytes = 4;
        Session session(limits);
        session.state.requestActive = true;
        session.state.requestDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        session.state.remoteFiles.resize(1);
        session.state.fileWorker = std::make_shared<cli::ClipboardTaskWorker>();
        require(session.state.fileWorker->submit([] { return cli::ClipboardTaskWorker::Result{"oversized", {}}; }),
                "oversized prepared task rejected before transport");
        await([&] {
            return !cli::serviceClipboardSession(*session.writer, session.keyId, session.key, "local", session.state,
                                                 session.err);
        });
        require(session.writer->failed() && !session.writer->pending() && session.state.clipboardSessionFailed &&
                    !session.state.requestActive && session.state.remoteFiles.empty(),
                "prepared-frame rejection did not cancel clipboard state and close the stream");
        char byte;
        require(recv(session.receiver.get(), &byte, 1, MSG_DONTWAIT) == 0 && !session.writer->queueFrame("late"),
                "prepared-frame failure allowed later output");
    }
}

}  // namespace

int main() {
    try {
        testTextCorrelationAndRetries();
        testSequentialRangesAndStaleFiles();
        testRejectedDescriptorSetsAndRanges();
        testErrorsAndReset();
        testReceiveDiagnosticsDoNotExposeClipboard();
        testBackgroundServingAndAdvertisementValidation();
        testResetCancelsPreparedFrames();
        testSameSizeEditRejectsRemainingRanges();
        testExplicitAdvertisementsShareFifo();
        testExplicitAdvertisementFailureKeepsState();
        testPreparedFramesDoNotWaitForSlowReader();
        testExplicitPacketAndCompletionFailuresCloseSession();
    } catch (const std::exception& error) {
        std::cerr << "clipboard session test failed: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
