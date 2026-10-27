#pragma once

#include <cstddef>
#include <cstdint>

namespace logi::flow {

inline constexpr std::size_t kClipboardChunkBytes = std::size_t{256} * 1024;
inline constexpr std::uint64_t kMaxClipboardTransferBytes = 64ULL * 1024ULL * 1024ULL;
inline constexpr std::size_t kMaxClipboardFileCount = 128;

}  // namespace logi::flow
