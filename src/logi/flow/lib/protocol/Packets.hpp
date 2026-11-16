#pragma once

#include "core/Result.hpp"
#include "logi/flow/lib/protocol/MarconiCrypto.hpp"

#include <cstdint>
#include <string_view>

namespace logi::flow::lib {

struct FarsPacket {
    std::string klass;
    Bytes payload;
};
struct GlobalDataPayload {
    std::string ownerHostName;
    FarsPacket inner;
};
struct SetOwnerPayload {
    std::string previousHostName;
    std::uint8_t previousOs = 0;
    std::string currentHostName;
    std::uint8_t currentOs = 0;
};

[[nodiscard]] Bytes makeFarsPacket(std::string_view packetClass, std::uint16_t version, const Bytes& payload);
[[nodiscard]] bool parseFarsPacket(const Bytes& body, FarsPacket* packet);
[[nodiscard]] bool parseFarsPacket(const Bytes& body, std::string* klass, Bytes* payload);
[[nodiscard]] core::Result<FarsPacket> parseFarsPacketResult(const Bytes& body);

}  // namespace logi::flow::lib
