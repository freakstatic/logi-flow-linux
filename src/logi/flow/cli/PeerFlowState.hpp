#pragma once

#include "logi/flow/cli/FlowOwnership.hpp"
#include "logi/flow/lib/MarconiCrypto.hpp"

#include <cstdint>
#include <iosfwd>

namespace logi::flow::cli {

using logi::flow::lib::Bytes;

struct PeerFlowState {
    FlowOwnership ownership;

    std::uint32_t direction = 0;
    float position = 0.0f;
    std::uint64_t seq = 0;
    bool seen = false;

    std::uint64_t ackSeq = 0;
    std::uint32_t ackTarget = 0;
    bool ackSeen = false;
};

void notePeerInitiateFlow(const Bytes& innerPayload, const char* prefix, PeerFlowState* stats, std::ostream& out);

}
