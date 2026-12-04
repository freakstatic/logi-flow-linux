#pragma once

#include "logi/flow/cli/CliTypes.hpp"
#include "logi/flow/cli/ClipboardSyncState.hpp"

#include <iosfwd>
#include <string>

namespace logi::flow::cli {

class AsyncSessionWriter;

[[nodiscard]] bool serviceClipboardSession(AsyncSessionWriter& transport, const Bytes& sessionKeyId,
                                           const Bytes& sessionKey, const std::string& localHostName,
                                           ClipboardSyncState& state, std::ostream& err);
void resetClipboardSession(ClipboardSyncState& state);

[[nodiscard]] bool handleClipboardPacket(AsyncSessionWriter& transport, const Bytes& sessionKeyId,
                                         const Bytes& sessionKey, const std::string& localHostName,
                                         ClipboardSyncState& clipboardState, const std::string& innerClass,
                                         const Bytes& innerPayload, std::ostream& out, std::ostream& err);

}
