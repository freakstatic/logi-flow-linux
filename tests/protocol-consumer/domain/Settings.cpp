#include "logi/flow/lib/protocol/Settings.hpp"

#include "logi/flow/lib/protocol/Packets.hpp"

#include <type_traits>

bool settingsDomain() {
    namespace w = logi::flow::lib;
    static_assert(!std::is_convertible_v<w::FlowChannelId, w::KeyboardChannelId>);
    static_assert(!std::is_convertible_v<w::FlowSlotId, w::FlowChannelId>);
    for (const auto channel : {0u, 1u, 2u, 255u, 0xffffffffu}) {
        if (w::flowSlotFromLocalChannel(w::FlowChannelId(channel)).value() != w::flowSlotFromLocalChannel(channel) ||
            w::defaultSettingsKeyboardChannel(w::FlowChannelId(channel)).value() !=
                w::defaultSettingsKeyboardChannel(channel))
            return false;
    }
    const auto body = w::makeSettingsBody("local", 0, "peer", 1, 7, true, true, 0, 2);
    const auto packet = w::parseFarsPacketResult(body);
    if (!packet)
        return false;
    const auto& payload = packet.value().payload;
    const auto rows = w::parseSettingsRows(payload);
    return rows.size() == 3 && w::settingsCounterFromPayload(payload, 0) == 7 &&
           w::analyzeSettingsReplyPlan(rows, "local", 0, "peer", 1).localChannel == w::FlowChannelId(0);
}
