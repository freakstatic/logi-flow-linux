#include "logi/flow/cli/ClipboardSession.hpp"

#include "logi/flow/cli/CliClipboard.hpp"
#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/ClipboardSourceIdentity.hpp"
#include "logi/flow/cli/SocketUtil.hpp"
#include "logi/flow/lib/FlowProtocol.hpp"

#include <openssl/rand.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <set>

namespace logi::flow::cli {
namespace {

namespace protocol = logi::flow::lib;
using Clock = std::chrono::steady_clock;
constexpr auto kRequestTimeout = std::chrono::seconds(300); // Native SyncOp timeout.
constexpr unsigned kMaxAttempts = 3;

void clearRequest(ClipboardSyncState& state) {
    state.requestActive = false;
    state.lastRequestedRemoteRequestId.clear();
    state.requestDeadline = {};
    state.requestAttempts = 0;
    for (auto& file : state.remoteFiles)
        file.requestId.clear();
}

void cancelRemote(ClipboardSyncState& state) {
    clearRequest(state);
    state.requestedRemoteFormat.clear();
    state.requestedRemoteHost.clear();
    state.clearRemotePending();
    state.remoteFilePending = false;
    state.remoteFileDescriptors.clear();
    state.remoteFiles.clear();
    state.remoteFileClipboardId.clear();
    state.remoteFileRequestId.clear();
}

bool failSession(int sock, ClipboardSyncState& state, std::ostream& err) {
    state.clipboardSessionFailed = true;
    cancelRemote(state);
    if (state.fileWorker)
        state.fileWorker->cancel();
    ::shutdown(sock, SHUT_RDWR);
    err << "clipboard session output failed\n";
    return false;
}

bool matches(const ClipboardSyncState& state, const std::string& host, const std::string& clipboard,
             const std::string& request) {
    return state.requestActive && !request.empty() && host == state.requestedRemoteHost &&
           clipboard == state.lastRequestedRemoteClipboardId && request == state.lastRequestedRemoteRequestId;
}

bool sameDescriptor(const protocol::FileDescriptor& a, const protocol::FileDescriptor& b) {
    return a.fileSystem == b.fileSystem && a.entryType == b.entryType && a.fileName == b.fileName &&
           a.filePath == b.filePath && a.fileSize == b.fileSize &&
           (a.fileSystem == protocol::FileDescriptor::POSIX ? a.mode == b.mode : a.attributes == b.attributes) &&
           a.creationTime == b.creationTime && a.lastAccessTime == b.lastAccessTime &&
           a.lastWriteTime == b.lastWriteTime;
}

bool regularDescriptor(const protocol::FileDescriptor& descriptor) {
    return descriptor.entryType == protocol::FileDescriptor::File &&
           ((descriptor.fileSystem == protocol::FileDescriptor::Windows && !(descriptor.attributes & 0x10)) ||
            (descriptor.fileSystem == protocol::FileDescriptor::POSIX && S_ISREG(descriptor.mode)));
}

bool requestRemote(int sock, const Bytes& keyId, const Bytes& key, const std::string& host,
                   ClipboardSyncState& state, std::ostream& err) {
    std::array<unsigned char, 16> random{};
    if (RAND_bytes(random.data(), random.size()) != 1) {
        err << "clipboard request ID generation failed\n";
        cancelRemote(state);
        return true;
    }
    const std::string id = protocol::bytesToHex(Bytes(reinterpret_cast<const char*>(random.data()), random.size()));
    Bytes frame;
    std::string error;
    ClipboardSyncState::RemoteFileTransfer* pendingFile = nullptr;
    if (state.requestedRemoteFormat != "file") {
        frame = protocol::makeGetFormatDataFrame(host, state.lastRequestedRemoteClipboardId, id,
                                                state.requestedRemoteFormat, keyId, key, &error);
    } else if (state.remoteFileClipboardId.empty()) {
        frame = protocol::makeGetFileDescriptorsFrame(host, state.lastRequestedRemoteClipboardId, id,
                                                     keyId, key, &error);
    } else {
        auto file = std::find_if(state.remoteFiles.begin(), state.remoteFiles.end(),
                                 [](const auto& entry) { return !entry.complete; });
        if (file == state.remoteFiles.end()) {
            clearRequest(state);
            state.remoteFilePending = true;
            return true;
        }
        pendingFile = &*file;
        file->requestedCount = static_cast<std::uint32_t>(std::min<std::uint64_t>(
            file->descriptor.fileSize - file->requestedOffset, protocol::kDefaultClipboardRequestedCount));
        frame = protocol::makeGetFileDataFrame(host, state.remoteFileClipboardId, id, file->descriptor.filePath,
                                              file->descriptor, file->requestedOffset, file->requestedCount,
                                              keyId, key, &error);
    }
    if (frame.empty()) {
        err << "clipboard request preparation failed\n";
        cancelRemote(state);
        return true;
    }
    if (!writeAll(sock, frame))
        return failSession(sock, state, err);
    if (pendingFile)
        pendingFile->requestId = id;
    state.lastRequestedRemoteRequestId = id;
    state.requestActive = true;
    ++state.requestAttempts;
    state.requestDeadline = Clock::now() + kRequestTimeout;
    return true;
}

Bytes errorFrame(const std::string& host, const std::string& clipboard, const std::string& request,
                 std::uint32_t code, const Bytes& keyId, const Bytes& key) {
    protocol::ErrorPayload error;
    error.hostName = host;
    error.clipboardId = clipboard;
    error.requestId = request;
    error.errorCode = code;
    error.message = "clipboard file unavailable";
    const auto body = protocol::makeErrorBody(error);
    return body.empty() ? Bytes{} : protocol::makeWrappedMarconiFrame(
        protocol::makeGlobalDataBody(host, body), protocol::kClipboardGlobalPad, keyId, key);
}

ClipboardTaskWorker::Result prepareFile(const protocol::GetFileDataPayload& request,
                                       const protocol::FileDescriptor& descriptor, const std::string& host,
                                       const Bytes& keyId, const Bytes& key) {
    auto failure = [&] {
        return ClipboardTaskWorker::Result{errorFrame(host, request.clipboardId, request.requestId, EIO, keyId, key),
                                            "clipboard file preparation failed"};
    };
    UniqueFd source(::open(descriptor.filePath.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    struct stat st {};
    auto unchanged = [&] {
        return fstat(source.get(), &st) == 0 && clipboardSourceUnchanged(descriptor, st);
    };
    if (!source || !unchanged())
        return failure();
    Bytes data(static_cast<std::size_t>(std::min<std::uint64_t>(request.requestedCount,
                                                              descriptor.fileSize - request.offset)), '\0');
    std::size_t done = 0;
    while (done < data.size()) {
        const auto count = pread(source.get(), data.data() + done, data.size() - done,
                                 static_cast<off_t>(request.offset + done));
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return failure();
        done += static_cast<std::size_t>(count);
    }
    if (!unchanged())
        return failure();
    std::string error;
    auto frame = protocol::makeFileDataFrame(host, request.clipboardId, request.requestId, descriptor.filePath,
                                            descriptor, data, request.offset, request.requestedCount, keyId, key, &error);
    if (frame.empty())
        return failure();
    return {std::move(frame), {}};
}

} // namespace

void resetClipboardSession(ClipboardSyncState& state) {
    if (state.fileWorker)
        state.fileWorker->cancel();
    cancelRemote(state);
    state.lastRequestedRemoteClipboardId.clear();
    state.clipboardSessionFailed = false;
}

bool serviceClipboardSession(int sock, const Bytes& keyId, const Bytes& key, const std::string& host,
                             ClipboardSyncState& state, std::ostream& err) {
    if (state.clipboardSessionFailed)
        return false;
    if (state.fileWorker) {
        for (auto& result : state.fileWorker->takeCompleted()) {
            if (!result.error.empty())
                err << "clipboard background preparation failed\n";
            if (!result.frame.empty() && !queueSessionFrame(sock, result.frame))
                return failSession(sock, state, err);
        }
    }
    if (state.requestActive && Clock::now() >= state.requestDeadline) {
        if (state.requestAttempts >= kMaxAttempts) {
            err << "clipboard request timed out\n";
            cancelRemote(state);
        } else {
            return requestRemote(sock, keyId, key, host, state, err);
        }
    }
    return true;
}

bool handleClipboardPacket(int sock, const Bytes& keyId, const Bytes& key, const std::string& host,
                            ClipboardSyncState& state, const std::string& innerClass, const Bytes& payload,
                            std::ostream& out, std::ostream& err, const char* logPrefix) {
    const auto kind = protocol::classifyClipboardPacket(innerClass);
    if (kind == protocol::ClipboardPacketKind::Unknown)
        return false;
    if (state.clipboardSessionFailed)
        return true;
    auto send = [&](const Bytes& frame) {
        if (frame.empty()) {
            err << "clipboard response preparation failed\n";
        } else if (!writeAll(sock, frame)) {
            (void)failSession(sock, state, err);
        }
    };
    switch (kind) {
        case protocol::ClipboardPacketKind::Update: {
            std::string remoteHost, clipboard;
            std::vector<std::string> formats;
            if (!protocol::parseClipboardUpdatePayload(payload, &remoteHost, &clipboard, &formats))
                break;
            if (clipboard.empty() || remoteHost.empty() || clipboard == state.lastRequestedRemoteClipboardId)
                break;
            cancelRemote(state);
            state.lastRequestedRemoteClipboardId = clipboard;
            const auto format = preferredClipboardFormat(formats);
            if (!format)
                break;
            state.requestedRemoteFormat = *format;
            state.requestedRemoteHost = remoteHost;
            (void)requestRemote(sock, keyId, key, host, state, err);
            break;
        }
        case protocol::ClipboardPacketKind::FormatData: {
            auto parsed = protocol::parseFormatDataPayloadResult(payload);
            if (!parsed)
                break;
            const auto& value = parsed.value();
            if (!matches(state, value.hostName, value.clipboardId, value.requestId) ||
                value.formatName != state.requestedRemoteFormat || state.requestedRemoteFormat == "file")
                break;
            state.rememberRemote(value.clipboardId, value.requestId, value.formatName, value.data);
            clearRequest(state);
            break;
        }
        case protocol::ClipboardPacketKind::FileDescriptors: {
            auto parsed = protocol::parseFileDescriptorsPayloadResult(payload);
            if (!parsed)
                break;
            const auto& value = parsed.value();
            if (!matches(state, value.hostName, value.clipboardId, value.requestId) ||
                state.requestedRemoteFormat != "file" || !state.remoteFileClipboardId.empty())
                break;
            std::set<std::string> paths;
            std::uint64_t total = 0;
            bool valid = value.descriptors.size() <= protocol::kMaxClipboardFileCount;
            for (const auto& descriptor : value.descriptors) {
                if (!regularDescriptor(descriptor) || descriptor.filePath.empty() ||
                    !paths.insert(descriptor.filePath).second ||
                    descriptor.fileSize > protocol::kMaxClipboardTransferSize - total) {
                    valid = false;
                    break;
                }
                total += descriptor.fileSize;
            }
            if (!valid) {
                err << "clipboard descriptor set rejected\n";
                cancelRemote(state);
                break;
            }
            clearRequest(state);
            state.remoteFileDescriptors = value.descriptors;
            state.remoteFileClipboardId = value.clipboardId;
            state.remoteFileRequestId = value.requestId;
            for (const auto& descriptor : value.descriptors) {
                ClipboardSyncState::RemoteFileTransfer file;
                file.descriptor = descriptor;
                file.totalSize = descriptor.fileSize;
                file.complete = descriptor.fileSize == 0;
                file.initialized = file.complete;
                state.remoteFiles.push_back(std::move(file));
            }
            (void)requestRemote(sock, keyId, key, host, state, err);
            break;
        }
        case protocol::ClipboardPacketKind::FileData: {
            auto parsed = protocol::parseFileDataPayloadResult(payload);
            if (!parsed)
                break;
            const auto& value = parsed.value();
            if (!matches(state, value.hostName, value.clipboardId, value.requestId) ||
                state.requestedRemoteFormat != "file" || value.clipboardId != state.remoteFileClipboardId)
                break;
            auto file = std::find_if(state.remoteFiles.begin(), state.remoteFiles.end(),
                                     [&](const auto& entry) { return entry.requestId == value.requestId; });
            if (file == state.remoteFiles.end())
                break;
            // Strict range policy: no overlapping, short, unsolicited or EOF chunks.
            // We request min(remaining, 8 MiB), so the peer must return exactly that range.
            if (file->complete || value.filePath != file->descriptor.filePath ||
                !sameDescriptor(value.descriptor, file->descriptor) || value.offset != file->requestedOffset ||
                value.requestedCount != file->requestedCount || value.data.size() != file->requestedCount) {
                err << "clipboard file range rejected\n";
                cancelRemote(state);
                break;
            }
            if (!file->initialized) {
                file->data.resize(static_cast<std::size_t>(file->descriptor.fileSize));
                file->initialized = true;
            }
            std::memcpy(file->data.data() + file->requestedOffset, value.data.data(), value.data.size());
            file->requestedOffset += value.data.size();
            file->complete = file->requestedOffset == file->descriptor.fileSize;
            clearRequest(state);
            (void)requestRemote(sock, keyId, key, host, state, err);
            break;
        }
        case protocol::ClipboardPacketKind::Error: {
            auto parsed = protocol::parseErrorPayloadResult(payload);
            if (parsed && matches(state, parsed.value().hostName, parsed.value().clipboardId, parsed.value().requestId)) {
                err << logPrefix << " request failed code=" << parsed.value().errorCode << "\n";
                cancelRemote(state);
            }
            break;
        }
        case protocol::ClipboardPacketKind::GetFormatData: {
            std::string remoteHost, clipboard, request, format;
            if (!protocol::parseGetFormatDataPayload(payload, &remoteHost, &clipboard, &request, &format) ||
                request.empty() || clipboard.empty() || clipboard != state.localClipboardId || format != state.localFormat)
                break;
            std::string message;
            const auto response = sendClipboardFormatDataReply(sock, keyId, key, host, state, clipboard, request,
                                                               format, &message);
            if (!startsWith(response, "ok")) {
                // Helper errors are local, but don't log payload contents.
                err << "clipboard text response failed\n";
                (void)failSession(sock, state, err);
            }
            break;
        }
        case protocol::ClipboardPacketKind::GetFileDescriptors: {
            auto parsed = protocol::parseGetFileDescriptorsPayloadResult(payload);
            if (!parsed || parsed.value().requestId.empty() || parsed.value().clipboardId.empty() ||
                parsed.value().clipboardId != state.localFileClipboardId)
                break;
            send(protocol::makeFileDescriptorsFrame(host, parsed.value().clipboardId, parsed.value().requestId,
                                                    state.localFileDescriptors, keyId, key));
            break;
        }
        case protocol::ClipboardPacketKind::GetFileData: {
            auto parsed = protocol::parseGetFileDataPayloadResult(payload);
            if (!parsed)
                break;
            const auto& value = parsed.value();
            if (value.clipboardId.empty() || value.clipboardId != state.localFileClipboardId || value.requestId.empty())
                break;
            auto file = std::find_if(state.localFileDescriptors.begin(), state.localFileDescriptors.end(),
                                     [&](const auto& entry) {
                                         return entry.filePath == value.filePath && sameDescriptor(entry, value.descriptor);
                                     });
            if (file == state.localFileDescriptors.end() || !regularDescriptor(*file) ||
                file->fileSize > protocol::kMaxClipboardFileSize || value.offset > file->fileSize ||
                value.requestedCount > protocol::kDefaultClipboardRequestedCount ||
                (value.requestedCount == 0 && value.offset != file->fileSize)) {
                send(errorFrame(host, value.clipboardId, value.requestId, EINVAL, keyId, key));
                break;
            }
            if (!state.fileWorker)
                state.fileWorker = std::make_shared<ClipboardTaskWorker>();
            // Everything captured is immutable; no state references or socket access on the worker.
            if (!state.fileWorker->submit([request = value, descriptor = *file, host, keyId, key] {
                    return prepareFile(request, descriptor, host, keyId, key);
                })) {
                err << "clipboard background queue full\n";
                send(errorFrame(host, value.clipboardId, value.requestId, EBUSY, keyId, key));
            }
            break;
        }
        case protocol::ClipboardPacketKind::GetFolderFileDescriptors:
            err << "clipboard folders unsupported\n";
            break;
        default:
            break;
    }
    (void)out;
    return true;
}

} // namespace logi::flow::cli
