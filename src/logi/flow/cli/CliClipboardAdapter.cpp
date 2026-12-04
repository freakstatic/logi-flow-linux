#include "logi/flow/cli/CliClipboardAdapter.hpp"

#include "logi/flow/cli/ClipboardSourceIdentity.hpp"
#include "logi/flow/cli/SocketUtil.hpp"
#include "logi/flow/session/ClipboardSession.hpp"

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <ostream>

namespace logi::flow::cli {
namespace {

ClipboardTaskWorker::Result prepareFile(const lib::GetFileDataPayload& request, const lib::FileDescriptor& descriptor,
                                        const std::string& host, const Bytes& keyId, const Bytes& key) {
    auto failure = [&] {
        return ClipboardTaskWorker::Result{
            session::clipboardErrorFrame(host, request.clipboardId, request.requestId, EIO, keyId, key),
            "clipboard file preparation failed"};
    };
    UniqueFd source(::open(descriptor.filePath.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    struct stat st{};
    auto unchanged = [&] { return fstat(source.get(), &st) == 0 && clipboardSourceUnchanged(descriptor, st); };
    if (!source || !unchanged())
        return failure();
    Bytes data(
        static_cast<std::size_t>(std::min<std::uint64_t>(request.requestedCount, descriptor.fileSize - request.offset)),
        '\0');
    std::size_t done = 0;
    while (done < data.size()) {
        const auto count =
            pread(source.get(), data.data() + done, data.size() - done, static_cast<off_t>(request.offset + done));
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return failure();
        done += static_cast<std::size_t>(count);
    }
    if (!unchanged())
        return failure();
    auto frame = lib::makeFileDataFrame(host, request.clipboardId, request.requestId, descriptor.filePath, descriptor,
                                        data, request.offset, request.requestedCount, keyId, key);
    if (frame.empty())
        return failure();
    return {std::move(frame), {}};
}

session::ClipboardServices servicesFor(AsyncSessionWriter& transport, const Bytes& keyId, const Bytes& key,
                                       const std::string& host, ClipboardSyncState& state, std::ostream& diagnostic) {
    return {.send = [&transport](const Bytes& frame) { return transport.sendControlFrame(frame); },
            .prepareFile =
                [&](const lib::GetFileDataPayload& request, const lib::FileDescriptor& descriptor) {
                    if (!state.fileWorker)
                        state.fileWorker = std::make_shared<ClipboardTaskWorker>();
                    return state.fileWorker->submit([request, descriptor, host, keyId, key] {
                        return prepareFile(request, descriptor, host, keyId, key);
                    });
                },
            .cancelWork =
                [&state] {
                    if (state.fileWorker)
                        state.fileWorker->cancel();
                },
            .outputFailed = [&transport] { shutdown(transport.descriptor(), SHUT_RDWR); },
            .diagnostic =
                [&diagnostic](const std::string& message) {
                    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                        std::chrono::steady_clock::now().time_since_epoch())
                                        .count();
                    diagnostic << "[monotonicMs=" << ms << "] " << message << '\n';
                }};
}

}  // namespace

void resetClipboardSession(ClipboardSyncState& state) {
    session::ClipboardServices services;
    services.cancelWork = [&] {
        if (state.fileWorker)
            state.fileWorker->cancel();
    };
    session::resetClipboardSession(state, services);
}

bool serviceClipboardSession(AsyncSessionWriter& transport, const Bytes& keyId, const Bytes& key,
                             const std::string& host, ClipboardSyncState& state, std::ostream& err) {
    if (state.clipboardSessionFailed)
        return false;
    if (state.fileWorker) {
        for (auto& result : state.fileWorker->takeCompleted()) {
            if (!result.error.empty())
                err << "clipboard background preparation failed\n";
            if (!result.frame.empty() && !transport.queueFrame(result.frame)) {
                resetClipboardSession(state);
                state.clipboardSessionFailed = true;
                shutdown(transport.descriptor(), SHUT_RDWR);
                return false;
            }
        }
    }
    return session::serviceClipboardSession(keyId, key, host, state,
                                            servicesFor(transport, keyId, key, host, state, err), err);
}

bool handleClipboardPacket(AsyncSessionWriter& transport, const Bytes& keyId, const Bytes& key, const std::string& host,
                           ClipboardSyncState& state, const std::string& klass, const Bytes& payload, std::ostream& out,
                           std::ostream& err) {
    return session::handleClipboardPacket(keyId, key, host, state, servicesFor(transport, keyId, key, host, state, out),
                                          klass, payload, err);
}

}  // namespace logi::flow::cli
