#pragma once

#include "logi/flow/lib/session/ClipboardState.hpp"

#include <functional>
#include <iosfwd>

namespace logi::flow::session {

// Callbacks execute on the caller's thread and must not re-enter this state.
// send accepts a frame into the host's FIFO. prepareFile queues immutable work;
// the host validates/reads content and sends its result on this same connection.
// cancelWork must invalidate prior jobs, including their eventual completions.
struct ClipboardServices {
    std::function<bool(const Bytes&)> send;
    std::function<bool(const lib::GetFileDataPayload&, const lib::FileDescriptor&)> prepareFile;
    std::function<void()> cancelWork;
    std::function<void()> outputFailed;
    std::function<std::chrono::steady_clock::time_point()> now = [] { return std::chrono::steady_clock::now(); };
    std::function<void(const std::string&)> diagnostic;
};

[[nodiscard]] std::optional<std::string> preferredClipboardFormat(const std::vector<std::string>& formats);
[[nodiscard]] Bytes clipboardErrorFrame(const std::string& host, const std::string& clipboard,
                                        const std::string& request, std::uint32_t code, const Bytes& keyId,
                                        const Bytes& key);
void resetClipboardSession(ClipboardState& state, const ClipboardServices& services);
[[nodiscard]] bool serviceClipboardSession(const Bytes& keyId, const Bytes& key, const std::string& host,
                                           ClipboardState& state, const ClipboardServices& services, std::ostream& err);
[[nodiscard]] bool handleClipboardPacket(const Bytes& keyId, const Bytes& key, const std::string& host,
                                         ClipboardState& state, const ClipboardServices& services,
                                         const std::string& klass, const Bytes& payload, std::ostream& err);

}  // namespace logi::flow::session
