#pragma once

#include "logi/flow/cli/ClipboardSyncState.hpp"
#include "logi/flow/cli/CliTypes.hpp"

#include <iosfwd>
#include <string>

namespace logi::flow::cli {

// Handle clipboard-related inner packets for an active Flow session.
// Returns true when the packet was recognized as a clipboard packet, false when
// the caller should keep processing it as some other packet class.
[[nodiscard]] bool handleClipboardPacket(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                         std::uint32_t localChannel, const std::string& localHostName,
                                         const Bytes& bootstrapKeyId, const Bytes& bootstrapKey,
                                         ClipboardSyncState& clipboardState, const std::string& innerClass,
                                         const Bytes& innerPayload, std::ostream& out, std::ostream& err,
                                         const char* logPrefix = "clipboard");

}  // namespace logi::flow::cli
