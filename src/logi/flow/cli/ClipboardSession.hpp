#pragma once

#include "logi/flow/cli/ClipboardSyncState.hpp"
#include "logi/flow/cli/CliTypes.hpp"

#include <iosfwd>
#include <string>

namespace logi::flow::cli {

// Handle clipboard-related GlobalData inner packets for an active Flow session.
// Returns true when the packet was recognized as a clipboard packet, false when
// the caller should keep processing it as some other GlobalData inner class.
[[nodiscard]] bool handleClipboardGlobalDataPacket(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                                   const std::string& localHostName, ClipboardSyncState& clipboardState,
                                                   const std::string& globalInnerClass, const Bytes& globalInnerPayload,
                                                   std::ostream& out, std::ostream& err,
                                                   const char* logPrefix = "clipboard");

}  // namespace logi::flow::cli
