// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>

namespace logi::flow::ui {

// Strongly-typed screen edge identifiers aligned with EdgeDetector::Side.
enum class EdgeSide : int {
    Left = 0,
    Right = 1,
    Top = 2,
    Bottom = 3,
};

inline constexpr std::array<EdgeSide, 4> kAllEdgeSides{
    EdgeSide::Left,
    EdgeSide::Right,
    EdgeSide::Top,
    EdgeSide::Bottom,
};

[[nodiscard]] constexpr int toInt(EdgeSide side) noexcept {
    return static_cast<int>(side);
}

[[nodiscard]] constexpr std::optional<EdgeSide> toEdgeSide(int side) noexcept {
    switch (side) {
        case 0:
            return EdgeSide::Left;
        case 1:
            return EdgeSide::Right;
        case 2:
            return EdgeSide::Top;
        case 3:
            return EdgeSide::Bottom;
        default:
            return std::nullopt;
    }
}

// Flow direction byte matching EdgeDetector::Direction (Reverse=0, Forward=1).
[[nodiscard]] constexpr int edgeDirection(EdgeSide side) noexcept {
    return (side == EdgeSide::Left || side == EdgeSide::Top) ? 0 : 1;
}

[[nodiscard]] constexpr std::string_view edgeSideName(EdgeSide side) noexcept {
    switch (side) {
        case EdgeSide::Left:
            return "left";
        case EdgeSide::Right:
            return "right";
        case EdgeSide::Top:
            return "top";
        case EdgeSide::Bottom:
            return "bottom";
    }
    return "unknown";
}

// Portal InputCapture barrier ID encoding shared between the portal helper
// (PortalInputCapture) and the GUI coordinator (PortalEdgeDetector).
inline constexpr std::uint32_t kPortalBarrierStride = 4u;
inline constexpr std::uint32_t kMaxPortalConfiguration =
    (std::numeric_limits<std::uint32_t>::max() - 1u) / kPortalBarrierStride - 1u;

[[nodiscard]] constexpr std::uint32_t portalBarrierId(std::uint32_t configuration, EdgeSide side) noexcept {
    return configuration == 0u ? 1u
                               : configuration * kPortalBarrierStride + static_cast<std::uint32_t>(toInt(side)) + 1u;
}

[[nodiscard]] constexpr std::optional<EdgeSide> edgeSideFromPortalBarrier(std::uint32_t configuration,
                                                                          std::uint32_t barrierId) noexcept {
    if (configuration == 0u || configuration > kMaxPortalConfiguration)
        return std::nullopt;
    const std::uint32_t base = configuration * kPortalBarrierStride + 1u;
    if (barrierId < base || barrierId >= base + kPortalBarrierStride)
        return std::nullopt;
    return toEdgeSide(static_cast<int>(barrierId - base));
}

}  // namespace logi::flow::ui
