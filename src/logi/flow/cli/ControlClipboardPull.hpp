#pragma once

#include "logi/flow/cli/CliTypes.hpp"

#include <functional>
#include <iosfwd>

namespace logi::flow::cli {

using ClipboardControlRequest = std::function<bool(const Bytes& request, Bytes* response)>;

// CLI-side multi-request pull workflow. The injected request reports transport
// errors itself. Emit complete text/file results, flush/check stdout, then ACK;
// never consume a pending update after a partial/invalid transfer or output error.
int commandClipboardPull(const Bytes& initialReply, const ClipboardControlRequest& request,
                         std::ostream& out, std::ostream& err);

}  // namespace logi::flow::cli
