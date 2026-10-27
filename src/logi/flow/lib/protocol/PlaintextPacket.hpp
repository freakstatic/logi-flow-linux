#pragma once

#include "logi/flow/lib/protocol/FlowProtocol.hpp"

#include <optional>

namespace logi::flow::lib {

struct PlaintextFarsPacket {
    std::optional<int> offset;
    Bytes body;
    FarsPacket packet;

    [[nodiscard]] bool parsed() const noexcept { return !packet.klass.empty(); }
    [[nodiscard]] const std::string& klass() const noexcept { return packet.klass; }
    [[nodiscard]] const Bytes& payload() const noexcept { return packet.payload; }
};

[[nodiscard]] PlaintextFarsPacket parsePlaintextFarsPacket(const Bytes& plaintext);

}  // namespace logi::flow::lib
