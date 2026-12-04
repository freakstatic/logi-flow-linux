#include "logi/flow/lib/session/ClipboardSession.hpp"

#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <ostream>
#include <set>

namespace logi::flow::session {
namespace {

namespace protocol = logi::flow::lib;
constexpr auto kRequestTimeout = std::chrono::seconds(300);  // Native SyncOp timeout.
constexpr unsigned kMaxAttempts = 3;

void trace(const ClipboardServices& services, const std::string& message) {
    if (services.diagnostic)
        services.diagnostic(message);
}

void clearRequest(ClipboardState& state) {
    state.requestActive = false;
    state.lastRequestedRemoteRequestId.clear();
    state.requestDeadline = {};
    state.requestAttempts = 0;
    for (auto& file : state.remoteFiles)
        file.requestId.clear();
}

void cancelRemote(ClipboardState& state) {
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

bool failSession(const ClipboardServices& services, ClipboardState& state, std::ostream& err) {
    state.clipboardSessionFailed = true;
    cancelRemote(state);
    if (services.cancelWork)
        services.cancelWork();
    if (services.outputFailed)
        services.outputFailed();
    err << "clipboard session output failed\n";
    return false;
}

bool matches(const ClipboardState& state, const std::string& host, const std::string& clipboard,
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
            (descriptor.fileSystem == protocol::FileDescriptor::POSIX && (descriptor.mode & 0170000) == 0100000));
}

bool requestRemote(const ClipboardServices& services, const Bytes& keyId, const Bytes& key, const std::string& host,
                   ClipboardState& state, std::ostream& err) {
    std::array<unsigned char, 16> random{};
    if (RAND_bytes(random.data(), random.size()) != 1) {
        err << "clipboard request ID generation failed\n";
        cancelRemote(state);
        return true;
    }
    const std::string id = protocol::bytesToHex(Bytes(reinterpret_cast<const char*>(random.data()), random.size()));
    Bytes frame;
    std::string error;
    ClipboardState::RemoteFileTransfer* pendingFile = nullptr;
    if (state.requestedRemoteFormat != "file") {
        frame = protocol::makeGetFormatDataFrame(host, state.lastRequestedRemoteClipboardId, id,
                                                 state.requestedRemoteFormat, keyId, key, &error);
    } else if (state.remoteFileClipboardId.empty()) {
        frame =
            protocol::makeGetFileDescriptorsFrame(host, state.lastRequestedRemoteClipboardId, id, keyId, key, &error);
    } else {
        auto file = std::ranges::find_if(state.remoteFiles, [](const auto& entry) { return !entry.complete; });
        if (file == state.remoteFiles.end()) {
            clearRequest(state);
            state.remoteFilePending = true;
            trace(services, "clipboard stage=files-ready count=" + std::to_string(state.remoteFiles.size()));
            return true;
        }
        pendingFile = &*file;
        file->requestedCount = static_cast<std::uint32_t>(std::min<std::uint64_t>(
            file->descriptor.fileSize - file->requestedOffset, protocol::kDefaultClipboardRequestedCount));
        frame = protocol::makeGetFileDataFrame(host, state.remoteFileClipboardId, id, file->descriptor.filePath,
                                               file->descriptor, file->requestedOffset, file->requestedCount, keyId,
                                               key, &error);
    }
    if (frame.empty()) {
        err << "clipboard request preparation failed\n";
        cancelRemote(state);
        return true;
    }
    if (!services.send || !services.send(frame))
        return failSession(services, state, err);
    if (pendingFile)
        pendingFile->requestId = id;
    state.lastRequestedRemoteRequestId = id;
    state.requestActive = true;
    ++state.requestAttempts;
    state.requestDeadline = (services.now ? services.now() : std::chrono::steady_clock::now()) + kRequestTimeout;
    trace(services, std::string("clipboard stage=request kind=") +
                        (pendingFile                             ? "file-data"
                         : state.requestedRemoteFormat == "file" ? "file-descriptors"
                                                                 : "text") +
                        " attempt=" + std::to_string(state.requestAttempts) +
                        (pendingFile ? " offset=" + std::to_string(pendingFile->requestedOffset) +
                                           " count=" + std::to_string(pendingFile->requestedCount)
                                     : ""));
    return true;
}

}  // namespace

Bytes clipboardErrorFrame(const std::string& host, const std::string& clipboard, const std::string& request,
                          std::uint32_t code, const Bytes& keyId, const Bytes& key) {
    protocol::ErrorPayload error;
    error.hostName = host;
    error.clipboardId = clipboard;
    error.requestId = request;
    error.errorCode = code;
    error.message = "clipboard file unavailable";
    const auto body = protocol::makeErrorBody(error);
    return body.empty() ? Bytes{}
                        : protocol::makeWrappedMarconiFrame(protocol::makeGlobalDataBody(host, body),
                                                            protocol::kClipboardGlobalPad, keyId, key);
}

void resetClipboardSession(ClipboardState& state, const ClipboardServices& services) {
    if (services.cancelWork)
        services.cancelWork();
    cancelRemote(state);
    state.lastRequestedRemoteClipboardId.clear();
    state.clipboardSessionFailed = false;
}

bool serviceClipboardSession(const Bytes& keyId, const Bytes& key, const std::string& host, ClipboardState& state,
                             const ClipboardServices& services, std::ostream& err) {
    if (state.clipboardSessionFailed)
        return false;
    const auto now = services.now ? services.now() : std::chrono::steady_clock::now();
    if (state.requestActive && now >= state.requestDeadline) {
        if (state.requestAttempts >= kMaxAttempts) {
            err << "clipboard request timed out\n";
            cancelRemote(state);
        } else {
            return requestRemote(services, keyId, key, host, state, err);
        }
    }
    return true;
}

bool handleClipboardPacket(const Bytes& keyId, const Bytes& key, const std::string& host, ClipboardState& state,
                           const ClipboardServices& services, const std::string& innerClass, const Bytes& payload,
                           std::ostream& err) {
    const auto kind = protocol::classifyClipboardPacket(innerClass);
    if (kind == protocol::ClipboardPacketKind::Unknown)
        return false;
    if (state.clipboardSessionFailed)
        return true;
    auto send = [&](const Bytes& frame) {
        if (frame.empty()) {
            err << "clipboard response preparation failed\n";
        } else if (!services.send || !services.send(frame)) {
            static_cast<void>(failSession(services, state, err));
        }
    };
    switch (kind) {
        case protocol::ClipboardPacketKind::Update: {
            std::string remoteHost, clipboard;
            std::vector<std::string> formats;
            if (!protocol::parseClipboardUpdatePayload(payload, &remoteHost, &clipboard, &formats)) {
                trace(services, "clipboard stage=update result=parse-rejected");
                break;
            }
            if (clipboard.empty() || remoteHost.empty() || clipboard == state.lastRequestedRemoteClipboardId) {
                trace(services, "clipboard stage=update result=empty-or-duplicate");
                break;
            }
            cancelRemote(state);
            state.lastRequestedRemoteClipboardId = clipboard;
            const auto format = preferredClipboardFormat(formats);
            const bool offersFile = std::ranges::find(formats, "file") != formats.end();
            trace(services, "clipboard stage=update formats=" + std::to_string(formats.size()) +
                                " offersFile=" + std::to_string(offersFile) + " selected=" +
                                (!format             ? "unsupported"
                                 : *format == "file" ? "file"
                                                     : "text"));
            if (!format)
                break;
            state.requestedRemoteFormat = *format;
            state.requestedRemoteHost = remoteHost;
            static_cast<void>(requestRemote(services, keyId, key, host, state, err));
            break;
        }
        case protocol::ClipboardPacketKind::FormatData: {
            auto parsed = protocol::parseFormatDataPayloadResult(payload);
            if (!parsed) {
                trace(services, "clipboard stage=text result=parse-rejected reason=" + parsed.error().message());
                break;
            }
            const auto& value = parsed.value();
            if (!matches(state, value.hostName, value.clipboardId, value.requestId) ||
                value.formatName != state.requestedRemoteFormat || state.requestedRemoteFormat == "file") {
                trace(services, "clipboard stage=text result=correlation-or-format-mismatch");
                break;
            }
            state.rememberRemote(value.clipboardId, value.requestId, value.formatName, value.data);
            clearRequest(state);
            trace(services, "clipboard stage=text-ready bytes=" + std::to_string(value.data.size()));
            break;
        }
        case protocol::ClipboardPacketKind::FileDescriptors: {
            auto parsed = protocol::parseFileDescriptorsPayloadResult(payload);
            if (!parsed) {
                trace(services,
                      "clipboard stage=file-descriptors result=parse-rejected reason=" + parsed.error().message());
                break;
            }
            const auto& value = parsed.value();
            if (!matches(state, value.hostName, value.clipboardId, value.requestId) ||
                state.requestedRemoteFormat != "file" || !state.remoteFileClipboardId.empty()) {
                trace(
                    services,
                    "clipboard stage=file-descriptors result=correlation-or-state-mismatch active=" +
                        std::to_string(state.requestActive) +
                        " hostMatch=" + std::to_string(value.hostName == state.requestedRemoteHost) +
                        " clipboardMatch=" + std::to_string(value.clipboardId == state.lastRequestedRemoteClipboardId) +
                        " requestMatch=" + std::to_string(value.requestId == state.lastRequestedRemoteRequestId));
                break;
            }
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
                trace(services, "clipboard stage=file-descriptors result=unsupported-or-over-limit count=" +
                                    std::to_string(value.descriptors.size()));
                cancelRemote(state);
                break;
            }
            clearRequest(state);
            state.remoteFileDescriptors = value.descriptors;
            state.remoteFileClipboardId = value.clipboardId;
            state.remoteFileRequestId = value.requestId;
            for (const auto& descriptor : value.descriptors) {
                ClipboardState::RemoteFileTransfer file;
                file.descriptor = descriptor;
                file.totalSize = descriptor.fileSize;
                file.complete = descriptor.fileSize == 0;
                file.initialized = file.complete;
                state.remoteFiles.push_back(std::move(file));
            }
            trace(services, "clipboard stage=file-descriptors result=accepted count=" +
                                std::to_string(value.descriptors.size()) + " bytes=" + std::to_string(total));
            static_cast<void>(requestRemote(services, keyId, key, host, state, err));
            break;
        }
        case protocol::ClipboardPacketKind::FileData: {
            auto parsed = protocol::parseFileDataPayloadResult(payload);
            if (!parsed) {
                trace(services, "clipboard stage=file-data result=parse-rejected reason=" + parsed.error().message());
                break;
            }
            const auto& value = parsed.value();
            if (!matches(state, value.hostName, value.clipboardId, value.requestId) ||
                state.requestedRemoteFormat != "file" || value.clipboardId != state.remoteFileClipboardId) {
                trace(
                    services,
                    "clipboard stage=file-data result=correlation-or-state-mismatch active=" +
                        std::to_string(state.requestActive) +
                        " hostMatch=" + std::to_string(value.hostName == state.requestedRemoteHost) +
                        " clipboardMatch=" + std::to_string(value.clipboardId == state.lastRequestedRemoteClipboardId) +
                        " requestMatch=" + std::to_string(value.requestId == state.lastRequestedRemoteRequestId));
                break;
            }
            auto file =
                std::ranges::find(state.remoteFiles, value.requestId, &ClipboardState::RemoteFileTransfer::requestId);
            if (file == state.remoteFiles.end())
                break;
            // Strict range policy: no overlapping, short, unsolicited or EOF chunks.
            // We request min(remaining, 8 MiB), so the peer must return exactly that range.
            if (file->complete || value.filePath != file->descriptor.filePath ||
                !sameDescriptor(value.descriptor, file->descriptor) || value.offset != file->requestedOffset ||
                value.requestedCount != file->requestedCount || value.data.size() != file->requestedCount) {
                err << "clipboard file range rejected\n";
                trace(services, "clipboard stage=file-data result=range-rejected descriptorMatch=" +
                                    std::to_string(sameDescriptor(value.descriptor, file->descriptor)) +
                                    " pathMatch=" + std::to_string(value.filePath == file->descriptor.filePath) +
                                    " offset=" + std::to_string(value.offset) +
                                    " expectedOffset=" + std::to_string(file->requestedOffset) +
                                    " count=" + std::to_string(value.requestedCount) +
                                    " expectedCount=" + std::to_string(file->requestedCount) +
                                    " bytes=" + std::to_string(value.data.size()));
                cancelRemote(state);
                break;
            }
            if (!file->initialized) {
                file->data.resize(static_cast<std::size_t>(file->descriptor.fileSize));
                file->initialized = true;
            }
            std::ranges::copy(value.data, file->data.data() + file->requestedOffset);
            file->requestedOffset += value.data.size();
            file->complete = file->requestedOffset == file->descriptor.fileSize;
            trace(services, "clipboard stage=file-data result=accepted bytes=" + std::to_string(value.data.size()) +
                                " received=" + std::to_string(file->requestedOffset) +
                                " total=" + std::to_string(file->descriptor.fileSize));
            clearRequest(state);
            static_cast<void>(requestRemote(services, keyId, key, host, state, err));
            break;
        }
        case protocol::ClipboardPacketKind::Error: {
            auto parsed = protocol::parseErrorPayloadResult(payload);
            if (parsed &&
                matches(state, parsed.value().hostName, parsed.value().clipboardId, parsed.value().requestId)) {
                err << "clipboard request failed code=" << parsed.value().errorCode << "\n";
                cancelRemote(state);
            }
            break;
        }
        case protocol::ClipboardPacketKind::GetFormatData: {
            std::string remoteHost, clipboard, request, format;
            if (!protocol::parseGetFormatDataPayload(payload, &remoteHost, &clipboard, &request, &format) ||
                request.empty() || clipboard.empty() || clipboard != state.localClipboardId ||
                format != state.localFormat)
                break;
            const auto frame =
                protocol::makeFormatDataFrame(host, clipboard, request, format, state.localData, keyId, key);
            if (frame.empty() || !services.send || !services.send(frame))
                static_cast<void>(failSession(services, state, err));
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
            auto file = std::ranges::find_if(state.localFileDescriptors, [&](const auto& entry) {
                return entry.filePath == value.filePath && sameDescriptor(entry, value.descriptor);
            });
            if (file == state.localFileDescriptors.end() || !regularDescriptor(*file) ||
                file->fileSize > protocol::kMaxClipboardFileSize || value.offset > file->fileSize ||
                value.requestedCount > protocol::kDefaultClipboardRequestedCount ||
                (value.requestedCount == 0 && value.offset != file->fileSize)) {
                send(clipboardErrorFrame(host, value.clipboardId, value.requestId, EINVAL, keyId, key));
                break;
            }
            if (!services.prepareFile || !services.prepareFile(value, *file)) {
                err << "clipboard background queue full\n";
                send(clipboardErrorFrame(host, value.clipboardId, value.requestId, EBUSY, keyId, key));
            }
            break;
        }
        case protocol::ClipboardPacketKind::GetFolderFileDescriptors:
            err << "clipboard folders unsupported\n";
            break;
        default:
            break;
    }
    return true;
}

std::optional<std::string> preferredClipboardFormat(const std::vector<std::string>& formats) {
    for (const auto& format : formats)
        if (format == "text/plain")
            return format;
    for (const auto& format : formats)
        if (format.starts_with("text/plain;"))
            return format;
    for (const auto& format : formats)
        if (format == "file")
            return format;
    return std::nullopt;
}

}  // namespace logi::flow::session
