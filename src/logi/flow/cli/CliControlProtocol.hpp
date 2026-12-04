#pragma once

#include "logi/flow/cli/CliTypes.hpp"

#include <cstdint>
#include <map>
#include <string>

namespace logi::flow::cli {

using ControlFields = std::map<std::string, std::string>;

[[nodiscard]] ControlFields parseControlFields(const Bytes& response);
[[nodiscard]] bool parseControlSize(const ControlFields& fields, const std::string& key, std::uint64_t maximum,
                                    std::uint64_t* size);
[[nodiscard]] bool decodeControlHex(const std::string& hex, Bytes* data);
[[nodiscard]] std::string formatHumanStatus(const Bytes& response);

/// Validate a single text/file clipboard chunk against its requested identity,
/// offset, and total size. On failure, `error` receives a concise reason.
[[nodiscard]] bool parseClipboardChunk(const Bytes& response, const std::string& expectedType,
                                       const std::string& clipboardId, std::uint64_t expectedOffset,
                                       std::uint64_t expectedTotalSize, Bytes* chunk, std::string* error);

[[nodiscard]] std::string makeClipboardAckRequest(const std::string& clipboardId);
[[nodiscard]] bool isClipboardAckSuccess(const Bytes& response);

}  // namespace logi::flow::cli
