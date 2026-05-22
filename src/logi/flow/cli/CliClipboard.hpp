
#pragma once

#include "logi/flow/cli/CliTypes.hpp"

#include <string>

namespace logi::flow::cli {

/// Build + write the two Marconi frames that push a clipboard entry to
/// the peer (ClipboardUpdatePacket + FormatDataPacket).  Returns a
/// status line suitable for sending back over the control socket.
Bytes sendClipboardControlFrames(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                 const std::string& localHostName, const Args& tokens, std::string* message);

}  // namespace logi::flow::cli
