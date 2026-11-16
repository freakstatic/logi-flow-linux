
//
// CliControl — control-socket protocol for the `logi-flow-cli daemon`.
//
// The control socket is a plain TCP socket on `127.0.0.1:59900` by
// default.  The protocol is line-based:
//
//     <verb> [key=value | key]...\n
//     <response with "ok" or "error" prefix>
//
// This file holds the client-side control command helpers:
// `queryControlStatus` / `waitForAdvertiseCompletion`, and the
// `commandControl` dispatcher that talks to a running daemon.

#pragma once

#include "logi/flow/cli/CliTypes.hpp"

#include <iosfwd>
#include <string>

namespace logi::flow::cli {

/// Open a TCP connection to the daemon's control socket, send `status`,
/// and capture the reply.
[[nodiscard]] bool queryControlStatus(const std::string& host, int port, Bytes* reply);

/// Poll the daemon's `status` until the peer reports `connected=1` or
/// the timeout elapses.
int waitForAdvertiseCompletion(const std::string& host, int port, int timeoutMs, std::ostream& out,
                               const std::string& peerId = {}, bool additive = false);

/// Top-level `logi-flow-cli control ...` command.  Forwards the verb to
/// the daemon over the control socket and prints the response.
int commandControl(const Args& args, std::ostream& out, std::ostream& err);

/// User-facing status summary. `control status` remains the raw protocol form.
int commandStatus(const Args& args, std::ostream& out, std::ostream& err);

/// Top-level `logi-flow-cli pair` command.  Forwards to the daemon via
/// `control advertise --pair`.
int commandPair(const Args& args, std::ostream& out, std::ostream& err);

/// Top-level `logi-flow-cli clipboard ...` command. Forwards clipboard
/// operations to the daemon control socket.
int commandClipboard(const Args& args, std::ostream& out, std::ostream& err);

}  // namespace logi::flow::cli
