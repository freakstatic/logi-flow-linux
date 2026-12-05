#pragma once

#include "logi/flow/cli/CliTypes.hpp"

#include <functional>
#include <iosfwd>

namespace logi::flow::cli {

using ClipboardControlRequest = std::function<bool(const Bytes& request, Bytes* response)>;

int commandClipboardPull(const Bytes& initialReply, const ClipboardControlRequest& exchange, std::ostream& out,
                         std::ostream& err);

}
