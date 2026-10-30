#pragma once

#include <cstdint>
#include <iomanip>
#include <locale>
#include <optional>
#include <sstream>
#include <string>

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

inline std::string formatFlowStatus(const FlowStatus& status) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    if (status.move) {
        out << ' ' << kMoveSequence << '=' << status.move->sequence
            << ' ' << kMoveDirection << '=' << status.move->direction
            << ' ' << kMovePosition << '=' << std::fixed << std::setprecision(6) << status.move->position;
    }
    if (status.acknowledgement) {
        out << ' ' << kAckSequence << '=' << status.acknowledgement->sequence
            << ' ' << kAckTarget << '=' << status.acknowledgement->target;
    }
    return out.str();
}

}  // namespace logi::flow::control
