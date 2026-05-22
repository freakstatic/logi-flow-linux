
//
// CliPeers — peer discovery and presentation for `logi-flow-cli`.
//
// `Peer` is a tiny POD-like row describing a Flow peer observed via UDP
// discovery.  `scanPeers` performs a one-shot UDP scan on the discovery
// port; `printPeers` renders a peer list as text or JSON.  The control
// plane uses `peersControlReply` to serialize the same list to the
// daemon's control socket.

#pragma once

#include "logi/flow/cli/CliTypes.hpp"

#include <cstdint>
#include <iosfwd>
#include <optional>
#include <string>
#include <vector>

namespace logi::flow::cli {

struct Peer {
    std::string address;
    std::uint16_t port = 0;
    std::string hostName;
    std::optional<std::uint32_t> flowChannel;
    std::string packetClass;
    std::string keyId;
    int packetSize = 0;
};

/// Open a UDP socket on the discovery port, broadcast a discovery packet
/// (if `active` is true), collect responses for `timeoutMs`, and return the
/// list of unique peers observed.
///
/// The bootstrap AES key is read from the protocol header; the returned
/// list may be empty if no peer answers.
[[nodiscard]] std::vector<Peer> scanPeers(const std::string& bindAddress, const std::string& broadcastAddress,
                                          int timeoutMs, bool active, std::ostream& err);

/// Render a peer list as either plain text (default) or JSON (`asJson`).
/// `debug` adds extra columns useful when triaging captures.
void printPeers(const std::vector<Peer>& peers, bool asJson, bool debug, std::ostream& out);

/// Serialise a peer list for the control-socket protocol.  Always emits a
/// `ok peers=N` header line followed by one line per peer.
[[nodiscard]] std::string peersControlReply(const std::vector<Peer>& peers, bool debug);

/// Top-level `logi-flow-cli scan` command.  Parses `--bind`, `--broadcast`,
/// `--timeout-ms`, `--passive`, `--json`, and `--debug` from the
/// remaining args and prints the discovered peers.
int commandScan(const Args& args, std::ostream& out, std::ostream& err);

}  // namespace logi::flow::cli
