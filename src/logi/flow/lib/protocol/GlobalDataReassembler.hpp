#pragma once

#include "logi/flow/lib/protocol/FlowProtocol.hpp"

#include <chrono>

namespace logi::flow::lib {

// Receive-side resource policies, not native fragmentation thresholds. Allow
// clipboard content plus bounded packet metadata/compression framing overhead.
inline constexpr std::size_t kMaxGlobalDataBytes =
    static_cast<std::size_t>(::logi::flow::kMaxClipboardTransferBytes) + (std::size_t{64} * 1024);
inline constexpr std::uint64_t kMaxGlobalDataFragments = 65536;
inline constexpr std::size_t kMaxGlobalDataHostBytes = 1024;
inline constexpr std::size_t kMaxGlobalDataClassBytes = 1024;

// One instance per authenticated tunnel/session. There is no transfer ID on
// this wire envelope, so only one sequential assembly can be pending at once.
class GlobalDataReassembler {
public:
    using Clock = std::chrono::steady_clock;
    explicit GlobalDataReassembler(Clock::duration timeout = std::chrono::seconds(30)) : _timeout(timeout) {}

    // Empty optional means incomplete. Any error discards pending state. An
    // expired assembly rejects a continuation, but permits a fresh fragment 1.
    // The deadline is measured from fragment 1, not extended by later fragments.
    [[nodiscard]] core::Result<std::optional<GlobalDataPayload>> accept(const Bytes& payload,
                                                                        Clock::time_point now = Clock::now());
    void reset() noexcept;

private:
    Clock::duration _timeout;
    Clock::time_point _started{};
    std::uint64_t _next_fragment = 1;
    std::uint64_t _fragment_count = 0;
    std::string _owner;
    Bytes _assembled;
};

}  // namespace logi::flow::lib
