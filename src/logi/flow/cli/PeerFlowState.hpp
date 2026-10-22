
#pragma once

#include "logi/flow/lib/MarconiCrypto.hpp"  // Bytes
#include "logi/flow/cli/FlowOwnership.hpp"

#include <cstdint>
#include <iosfwd>

namespace logi::flow::cli {

using logi::flow::lib::Bytes;

// Inbound InitiateFlowPacket / SetCurrentHost acknowledgement
// bookkeeping: tracks the latest flow request from the peer and the
// latest SetCurrentHost acknowledgement we observed.
//
// Used by the inbound session loop (status output + per-InitiateFlow
// log) and the outbound handshake (per-InitiateFlow log + per-SetCurrentHost
// ack).
struct PeerFlowState {
    FlowOwnership ownership;
    // --- latest peer InitiateFlow ---
    std::uint32_t direction = 0;  // 0 = forward, 1 = reverse (Logitech convention)
    float position = 0.0f;        // 0.0..1.0
    std::uint64_t seq = 0;        // increments on each new InitiateFlow
    bool seen = false;            // true once we've seen at least one

    // --- latest local InitiateFlow ack (SetCurrentHost reply) ---
    std::uint64_t ackSeq = 0;
    std::uint32_t ackTarget = 0;  // the flowChannel the peer told us to switch to
    bool ackSeen = false;
};

// Decode a peer InitiateFlowPacket's inner body into `stats` and
// log the result.  No-op (with a malformed-payload log) if the
// inner body is shorter than 8 bytes.
//
// The prefix is prepended to the log line ("peer" / "outbound peer")
// so the reader can tell which side saw the InitiateFlow.
void notePeerInitiateFlow(const Bytes& innerPayload, const char* prefix, PeerFlowState* stats, std::ostream& out);

}  // namespace logi::flow::cli
