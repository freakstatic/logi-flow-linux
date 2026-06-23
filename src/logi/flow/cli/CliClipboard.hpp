
#pragma once

#include "logi/flow/cli/ClipboardSyncState.hpp"
#include "logi/flow/cli/CliTypes.hpp"

#include <optional>
#include <string>
#include <vector>

namespace logi::flow::cli {

/// Build + write the two Marconi frames that push a clipboard entry to
/// the peer (ClipboardUpdatePacket + FormatDataPacket).  Returns a
/// status line suitable for sending back over the control socket.
Bytes sendClipboardControlFrames(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                 const std::string& localHostName, ClipboardSyncState& clipboardState,
                                 const Args& tokens, std::string* message);
[[nodiscard]] std::optional<std::string> preferredClipboardFormat(const std::vector<std::string>& formats);
[[nodiscard]] Bytes sendClipboardGetFormatDataFrame(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                                    const std::string& localHostName, const std::string& clipboardId,
                                                    const std::string& formatName, std::string* message);
[[nodiscard]] Bytes sendClipboardFormatDataReply(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                                 const std::string& localHostName, ClipboardSyncState& clipboardState,
                                                 const std::string& clipboardId, const std::string& requestId,
                                                 const std::string& formatName, std::string* message);

}  // namespace logi::flow::cli
