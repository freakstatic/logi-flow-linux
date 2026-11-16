#pragma once

#include "logi/flow/cli/ClipboardSyncState.hpp"
#include "logi/flow/cli/CliTypes.hpp"

#include <iosfwd>
#include <string>

namespace logi::flow::cli {

class AsyncSessionWriter;

// Called on each tunnel iteration. Worker completions are queued to the same
// session writer as all other frames; worker threads never write the socket.
[[nodiscard]] bool serviceClipboardSession(AsyncSessionWriter& transport, const Bytes& sessionKeyId,
                                           const Bytes& sessionKey, const std::string& localHostName,
                                           ClipboardSyncState& state, std::ostream& err);
void resetClipboardSession(ClipboardSyncState& state);

// Handle a clipboard-related inner packet for an active Flow session.
// Works for both DeviceData inner payloads and GlobalData inner payloads
// — the wire format is the same on both paths (ClipboardUpdatePacket /
// GetFormatDataPacket / FormatDataPacket).  Returns true when the
// packet was recognized as a clipboard packet, false when the caller
// should keep processing it as some other packet class.
//
// localChannel / bootstrapKeyId / bootstrapKey were removed when the
// clipboard protocol was rewritten to match the Windows Logi Options+
// wire format — those fields are no longer needed to build/send the
// clipboard frames (see CliClipboard.cpp).
[[nodiscard]] bool handleClipboardPacket(AsyncSessionWriter& transport, const Bytes& sessionKeyId,
                                         const Bytes& sessionKey, const std::string& localHostName,
                                         ClipboardSyncState& clipboardState, const std::string& innerClass,
                                         const Bytes& innerPayload, std::ostream& out, std::ostream& err,
                                         const char* logPrefix = "clipboard");

}  // namespace logi::flow::cli
