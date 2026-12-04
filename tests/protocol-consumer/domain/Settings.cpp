#include "logi/flow/lib/protocol/Settings.hpp"

#include "logi/flow/lib/protocol/Packets.hpp"
#include "logi/flow/lib/protocol/ProtocolContext.hpp"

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
    const auto codec = w::ProtocolContext::create({w::defaultDeviceIdentity(), {}});
    if (!codec)
        return false;
    const auto body = codec.value().settingsBody({
        .localHostName = "local",
        .localChannel = 0,
        .localKeyboardChannel = 0,
        .peerHostName = "peer",
        .peerChannel = 1,
        .peerKeyboardChannel = 2,
        .counter = 7,
        .peerEnabled = true,
        .localEnabled = true,
    });
    if (!body)
        return false;
    const auto packet = w::parseFarsPacketResult(body.value());
    if (!packet)
        return false;
    const auto& payload = packet.value().payload;
    const auto decoded = codec.value().settings(payload);
    if (!decoded)
        return false;
    const auto& rows = decoded.value().rows;
    const auto counter = codec.value().settingsCounter(payload);
    return rows.size() == 3 && counter && counter.value() == 7 &&
           w::analyzeSettingsReplyPlan(rows, "local", 0, "peer", 1).localChannel == w::FlowChannelId(0);
}
