#pragma once

#include "logi/flow/cli/CliTypes.hpp"
#include "logi/flow/cli/ClipboardSyncState.hpp"

#include <string>

namespace logi::flow::cli {

class AsyncSessionWriter;

Bytes sendClipboardControlFrames(AsyncSessionWriter& transport, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                 const std::string& localHostName, ClipboardSyncState& clipboardState,
                                 const Args& tokens, std::string* message);

Bytes sendClipboardFileControlFrames(AsyncSessionWriter& transport, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                     const std::string& localHostName, ClipboardSyncState& clipboardState,
                                     const Args& tokens, std::string* message);

}
