#pragma once

#include <cstdint>

namespace logi::flow::lib {

// Distinct wire metadata domains. These wrappers do not validate, normalize or
// add one to a native value; unknown keyboard channels retain their sentinel.
struct FlowChannelId {
    std::uint32_t raw = 0;
    constexpr explicit FlowChannelId(std::uint32_t value = 0) noexcept : raw(value) {}
    [[nodiscard]] constexpr std::uint32_t value() const noexcept { return raw; }
    [[nodiscard]] friend constexpr bool operator==(FlowChannelId, FlowChannelId) = default;
};

struct KeyboardChannelId {
    std::uint32_t raw = 0;
    constexpr explicit KeyboardChannelId(std::uint32_t value = 0) noexcept : raw(value) {}
    [[nodiscard]] constexpr std::uint32_t value() const noexcept { return raw; }
    [[nodiscard]] friend constexpr bool operator==(KeyboardChannelId, KeyboardChannelId) = default;
};

struct SettingsCounterValue {
    std::uint32_t raw = 0;
    constexpr explicit SettingsCounterValue(std::uint32_t value = 0) noexcept : raw(value) {}
    [[nodiscard]] constexpr std::uint32_t value() const noexcept { return raw; }
    [[nodiscard]] friend constexpr bool operator==(SettingsCounterValue, SettingsCounterValue) = default;
};

struct FlowSlotId {
    std::uint32_t raw = 0;
    constexpr explicit FlowSlotId(std::uint32_t value = 0) noexcept : raw(value) {}
    [[nodiscard]] constexpr std::uint32_t value() const noexcept { return raw; }
    [[nodiscard]] friend constexpr bool operator==(FlowSlotId, FlowSlotId) = default;
};

[[nodiscard]] constexpr std::uint32_t nextFlowChannel(std::uint32_t senderChannel) noexcept {
    return (senderChannel >= 1 && senderChannel <= 3) ? (senderChannel == 3 ? 1u : senderChannel + 1) : 1u;
}
[[nodiscard]] constexpr std::uint32_t flowSlotFromLocalChannel(std::uint32_t localChannel) noexcept {
    return localChannel;
}
[[nodiscard]] constexpr FlowSlotId flowSlotFromLocalChannel(FlowChannelId localChannel) noexcept {
    return FlowSlotId(flowSlotFromLocalChannel(localChannel.value()));
}
[[nodiscard]] constexpr std::uint32_t unsetSettingsKeyboardChannel() noexcept {
    return 0xffffffffu;
}
[[nodiscard]] constexpr std::uint32_t defaultSettingsKeyboardChannel(std::uint32_t localChannel) noexcept {
    const std::uint32_t flowSlot = flowSlotFromLocalChannel(localChannel);
    return flowSlot == 0 ? 1u : flowSlot;
}
[[nodiscard]] constexpr KeyboardChannelId defaultSettingsKeyboardChannel(FlowChannelId localChannel) noexcept {
    return KeyboardChannelId(defaultSettingsKeyboardChannel(localChannel.value()));
}

}  // namespace logi::flow::lib
