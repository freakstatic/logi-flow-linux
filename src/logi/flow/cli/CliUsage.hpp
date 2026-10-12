
//
// CliUsage — small CLI utilities shared by every subcommand of
// `logi-flow-cli`.  The functions here are split out of the original
// FlowCli.cpp so they can be tested and reused without dragging in the
// 2k-line `commandServePeer` state machine.
//
// Header is intentionally lightweight: just the function declarations
// and `<iosfwd>` for the ostream parameters.

#pragma once

#include "logi/flow/cli/CliTypes.hpp"

#include <iosfwd>
#include <string>
#include <string_view>

namespace logi::flow::cli {

/// Print the top-level CLI usage banner to `out`.
void usage(std::ostream& out);

/// Print help for a command topic. Returns false when the topic is unknown.
[[nodiscard]] bool usageForTopic(std::string_view topic, std::ostream& out);

/// Reject the (now removed) `--local-channel` argument with a friendly message.
/// Returns `true` when the argument was present (caller should return exit code 2).
[[nodiscard]] bool rejectRemovedLocalChannel(const Args& args, std::ostream& err);

/// JSON-escape a string per RFC 8259.  The output is a plain unquoted string
/// (no surrounding `"`); wrap it yourself if needed.
[[nodiscard]] std::string jsonEscape(std::string_view s);

/// JSON-encode a string AND wrap it in double quotes.  Convenience over
/// `jsonEscape` for the common "I'm emitting a JSON object" case.
[[nodiscard]] std::string jq(std::string_view s);

}  // namespace logi::flow::cli
