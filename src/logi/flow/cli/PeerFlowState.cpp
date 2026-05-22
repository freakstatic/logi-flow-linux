
#include "logi/flow/cli/PeerFlowState.hpp"

#include "logi/flow/cli/CliCommon.hpp"  // fmtFloat (logi::flow::cli)

#include <algorithm>
#include <bit>
#include <ostream>

namespace logi::flow::cli {

using logi::flow::lib::readU32BeAt;

void notePeerInitiateFlow(const Bytes& innerPayload, const char* prefix, PeerFlowState* stats, std::ostream& out) {
    if (innerPayload.size() < 8) {
        out << prefix << " InitiateFlowPacket malformed\n";
        return;
    }
    stats->direction = readU32BeAt(innerPayload, 0);
    stats->position = std::clamp(std::bit_cast<float>(readU32BeAt(innerPayload, 4)), 0.0f, 1.0f);
    stats->seen = true;
    ++stats->seq;
    out << prefix << " InitiateFlowPacket direction=" << stats->direction
        << " pos=" << cli::fmtFloat(stats->position, 6) << " seq=" << stats->seq << "\n";
}

}  // namespace logi::flow::cli
