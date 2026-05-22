
//
// ChannelScan — discover which Flow easy-switch channels are currently
// in use on the local network, then pick a free one for this host.
//
// When the daemon is started with --auto-flow-channel (or no explicit
// --flow-channel), commandServePeer used to drop into a ~60-line inline
// block that:
//
//   1. Listened on UDP/59870 and UDP/59871 for 10 seconds, decrypting
//      every reachable Flow frame and recording any `flowChannel=N`
//      value carried in its payload.
//   2. Built an `occupiedChannels` set.
//   3. Picked a free channel starting from `nextFlowChannel(*occupied)`
//      (or channel 2 as a last resort), and bumped away from any
//      channel that a beacon we just heard re-asserted.
//
// That block is self-contained — it takes two file descriptors, a
// bootstrap key, and a "skip my own IP" predicate — and produces a
// single int (the resolved local channel) plus a populated set of
// "every channel I saw traffic on."  Pulling it into a header keeps
// the session runtime readable and gives us a unit-testable seam
// (mock the two UDP fds with a pair of pipes, drive the loop with a
// synthetic Frame, assert the picked channel).

#pragma once

#include "logi/flow/cli/CliTypes.hpp"

#include <cstdint>
#include <iosfwd>
#include <optional>
#include <set>

namespace logi::flow::cli {

/// Output of a startup channel scan.  The caller is expected to use
/// `localChannel` as its local channel when present; if the scan never
/// resolved a free slot, `localChannel` stays empty.
struct ChannelScanResult {
    std::set<std::uint32_t> occupiedChannels;  // every flowChannel=N seen during the scan
    std::optional<int> localChannel;           // resolved free channel, or empty on no traffic
};

/// Listen on the given UDP sockets for `scanMs` milliseconds, collect
/// every Flow discovery/ping/beacon that decrypts with `bootstrapKey`
/// (skipping anything sent from `isSelfAddress`), then pick a free
/// channel.  Either socket descriptor may be -1 (skipped).  The
/// `isSelfAddress` predicate gets a string of the sender's address.
///
/// All diagnostics (startup scan progress, occupied list, the final
/// selection) go to `out`.  The 10-second default and the fallback
/// channel of 2 are baked in; both are constants the session runtime
/// would otherwise have to keep in sync.
[[nodiscard]] ChannelScanResult scanForFreeChannel(int udpFd, int udpPeerFd, const Bytes& bootstrapKey, int scanMs,
                                                   std::ostream& out);

}  // namespace logi::flow::cli
