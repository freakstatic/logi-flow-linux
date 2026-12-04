#pragma once

#include <cstdint>
#include <iomanip>
#include <locale>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>

namespace logi::flow::control {

// Local TCP control fields, not Flow wire-packet names. Keep producer and
// consumer spellings together; formatting remains compatible with existing CLI clients.
inline constexpr char kMoveSequence[] = "peerFlow.seq";
inline constexpr char kMoveDirection[] = "peerFlow.direction";
inline constexpr char kMovePosition[] = "peerFlow.position";
inline constexpr char kAckSequence[] = "peerFlow.ackSeq";
inline constexpr char kAckTarget[] = "peerFlow.ackTarget";

struct FlowMove {
    std::uint64_t sequence = 0;
    std::uint32_t direction = 0;
    double position = 0;
};

struct SwitchAcknowledgement {
    std::uint64_t sequence = 0;
    std::uint32_t target = 0;
};

struct FlowStatus {
    std::optional<FlowMove> move;
    std::optional<SwitchAcknowledgement> acknowledgement;
};

inline std::string formatFlowStatus(const FlowStatus& status, std::string_view prefix = {}) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    if (status.move) {
        out << ' ' << prefix << kMoveSequence << '=' << status.move->sequence << ' ' << prefix << kMoveDirection << '='
            << status.move->direction << ' ' << prefix << kMovePosition << '=' << std::fixed << std::setprecision(6)
            << status.move->position;
    }
    if (status.acknowledgement) {
        out << ' ' << prefix << kAckSequence << '=' << status.acknowledgement->sequence << ' ' << prefix << kAckTarget
            << '=' << status.acknowledgement->target;
    }
    return out.str();
}

}  // namespace logi::flow::control
