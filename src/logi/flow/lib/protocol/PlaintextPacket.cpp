#include "logi/flow/lib/protocol/PlaintextPacket.hpp"

#include "logi/flow/lib/protocol/MarconiCrypto.hpp"

namespace logi::flow::lib {

PlaintextFarsPacket parsePlaintextFarsPacket(const Bytes& plaintext) {
    PlaintextFarsPacket parsed;
    if (const auto offset = plaintextPacketOffset(plaintext); offset.has_value()) {
        parsed.offset = offset;
        parsed.body = plaintext.substr(static_cast<std::size_t>(offset.value()));
    } else {
        parsed.body = plaintext;
    }
    if (auto packet = parseFarsPacketResult(parsed.body))
        parsed.packet = std::move(packet.value());
    return parsed;
}

}  // namespace logi::flow::lib
