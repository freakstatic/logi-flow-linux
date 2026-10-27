#pragma once

#include "logi/flow/lib/protocol/FlowProtocol.hpp"

namespace logi::flow::lib {

struct SettingsPacket {
    std::string localHostName;
    std::uint32_t localChannel = 0;
    std::uint32_t localKeyboardChannel = unsetSettingsKeyboardChannel();
    std::string peerHostName;
    std::uint32_t peerChannel = 0;
    std::uint32_t peerKeyboardChannel = unsetSettingsKeyboardChannel();
    std::uint32_t counter = 0;
    bool peerEnabled = true;
    bool localEnabled = true;
    std::vector<SettingsRow> templateRows;
};

struct DecodedSettings {
    std::uint32_t counter = 0;
    std::vector<SettingsRow> rows;
    std::optional<Bytes> keyboardIdentity;
};

}  // namespace logi::flow::lib
