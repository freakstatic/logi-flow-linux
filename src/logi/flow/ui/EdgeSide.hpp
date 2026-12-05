#pragma once

#include <array>
#include <cstdint>
#include <limits>
#include <optional>

namespace logi::flow::ui {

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

inline constexpr std::uint32_t kPortalBarrierStride{4U};
inline constexpr std::uint32_t kPortalExtraBarrierBase{0x80000000U};
inline constexpr std::uint32_t kMaxPortalConfiguration{((kPortalExtraBarrierBase - 1U - 1U) / kPortalBarrierStride) -
                                                       1U};

[[nodiscard]] constexpr std::uint32_t portalBarrierId(std::uint32_t configuration, EdgeSide side) noexcept {
    return configuration == 0U ? 1U
                               : (configuration * kPortalBarrierStride) + static_cast<std::uint32_t>(toInt(side)) + 1U;
}

[[nodiscard]] constexpr std::optional<EdgeSide> edgeSideFromPortalBarrier(std::uint32_t configuration,
                                                                          std::uint32_t barrierId) noexcept {
    if (configuration == 0U || configuration > kMaxPortalConfiguration)
        return std::nullopt;
    const std::uint32_t base = (configuration * kPortalBarrierStride) + 1U;
    if (barrierId < base || barrierId >= base + kPortalBarrierStride)
        return std::nullopt;
    return toEdgeSide(static_cast<int>(barrierId - base));
}

}
