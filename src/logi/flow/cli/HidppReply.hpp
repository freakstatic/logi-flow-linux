#pragma once

#include "logi/flow/lib/MarconiCrypto.hpp"

namespace logi::flow::cli {

// HID notifications (software ID 0) and replies to another device/function
// cannot establish mouse ownership. Error replies echo the original command.
inline bool matchesHidppReply(const lib::Bytes& reply, std::uint8_t device,
                              std::uint8_t feature, std::uint8_t command) {
    const auto byte = [&](std::size_t i) { return static_cast<std::uint8_t>(reply[i]); };
    if (reply.size() < 4 || (byte(0) != 0x10 && byte(0) != 0x11) || byte(1) != device)
        return false;
    if (byte(2) == feature && byte(3) == command)
        return true;
    return reply.size() >= 6 && (byte(2) == 0x8f || byte(2) == 0xff) &&
           byte(3) == feature && byte(4) == command;
}

} // namespace logi::flow::cli
