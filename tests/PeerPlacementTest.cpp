#include "logi/flow/ui/DaemonStatusModel.hpp"
#include "logi/flow/ui/EdgeDetector.hpp"
#include "logi/flow/ui/PeerPlacement.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <utility>

namespace {
void require(bool condition, const char* message);

void independentPeerAssignments() {
    logi::flow::ui::PeerPlacements placements;
    require(placements.assign("A", 0) && placements.assign("B", 1), "independent peer assignment failed");
    const auto generation = placements.generation();
    require(placements.assign("A", 0) && placements.generation() == generation,
            "unchanged assignment invalidated an in-flight layout");
    require(!placements.assign("B", 0) && placements.side("A") == 0 && placements.side("B") == 1 &&
                placements.generation() == generation,
            "edge collision silently overwrote an existing destination");
    require(!placements.assign("", 2) && !placements.assign("B", 4), "invalid assignment accepted");
    require(placements.assign("B", 2) && placements.peerAt(0) == "A" && placements.peerAt(2) == "B" &&
                placements.peerAt(1).isEmpty(),
            "moving B changed A or left an old trigger");
    placements.retain({"B", "A"});
    require(placements.side("A") == 0 && placements.side("B") == 2,
            "status reorder changed identity-keyed assignments");
    placements.retain({"B"});
    require(!placements.side("A") && placements.peerAt(0).isEmpty() && placements.peerAt(2) == "B",
            "removing A rerouted its edge to B");
    require(placements.assign("B", std::nullopt) && placements.sides().isEmpty(),
            "unassigned peer retained a switching trigger");
}
namespace ui = logi::flow::ui;
using Edge = ui::EdgeDetector;

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

void preferencesAndDirections() {
    for (const auto [side, name] :
         {std::pair{Edge::Left, "left"}, {Edge::Right, "right"}, {Edge::Top, "top"}, {Edge::Bottom, "bottom"}})
        require(ui::serializePeerPlacement(side) == name && ui::parsePeerPlacement(name) == side,
                "placement preference serialization changed");
    require(ui::serializePeerPlacement(std::nullopt) == "auto" && ui::serializePeerPlacement(99) == "auto" &&
                !ui::parsePeerPlacement("auto") && !ui::parsePeerPlacement("LEFT") && !ui::parsePeerPlacement(" left "),
            "unknown/automatic preference behavior changed");
    for (const auto preferred :
         {std::optional<int>{}, std::optional<int>(Edge::Left), std::optional<int>(Edge::Right),
          std::optional<int>(Edge::Top), std::optional<int>(Edge::Bottom), std::optional<int>(99)}) {
        for (const auto direction : {std::optional<int>{}, std::optional<int>(Edge::Reverse),
                                     std::optional<int>(Edge::Forward), std::optional<int>(99)}) {
            for (const auto inferred :
                 {std::optional<ui::HorizontalPeerSide>{}, std::optional(ui::HorizontalPeerSide::Left),
                  std::optional(ui::HorizontalPeerSide::Right)}) {
                const auto result = ui::resolvePeerPlacement(preferred, direction, inferred);
                std::optional<int> expected;
                if (preferred)
                    expected = preferred;
                else if (direction)
                    expected = *direction == Edge::Reverse ? Edge::Left : Edge::Right;
                else if (inferred)
                    expected = *inferred == ui::HorizontalPeerSide::Left ? Edge::Left : Edge::Right;
                require(result == expected, "preference/last-flow/topology precedence changed");
            }
        }
    }
    const QPoint center(-100, 200);
    for (const auto [delta, side] : {std::pair{QPoint(-10, 10), Edge::Left},
                                     {QPoint(10, -10), Edge::Right},
                                     {QPoint(0, 0), Edge::Right},
                                     {QPoint(1, -2), Edge::Top},
                                     {QPoint(-1, 2), Edge::Bottom}})
        require(ui::placementSideFromPoint(center + delta, center) == side, "drop quadrant or diagonal tie changed");
    require(ui::placementSideFromPoint(QPoint(std::numeric_limits<int>::max(), 0),
                                       QPoint(std::numeric_limits<int>::min(), 0)) == Edge::Right,
            "large-coordinate quadrant calculation overflowed");
}

void singleScreenCursor() {
    const QRect screen(-100, -50, 101, 51);
    for (const auto position : {-3.0, 0.0, 0.5, 1.0, 3.0}) {
        for (const auto side : {Edge::Left, Edge::Right, Edge::Top, Edge::Bottom}) {
            const auto placed = ui::peerCursorPlacement({QRect{}, screen}, side, position);
            const auto pos = std::clamp(position, 0.0, 1.0);
            const auto primary = side == Edge::Left || side == Edge::Right ? -50 + static_cast<int>(pos * 50)
                                                                           : -100 + static_cast<int>(pos * 100);
            const QPoint expected = side == Edge::Left    ? QPoint(-98, primary)
                                    : side == Edge::Right ? QPoint(-2, primary)
                                    : side == Edge::Top   ? QPoint(primary, -48)
                                                          : QPoint(primary, -2);
            require(placed && placed->cursor == expected && placed->screen == screen && placed->total == screen &&
                        placed->position == pos,
                    "single-screen entry edge, normalization or margin changed");
        }
    }
    require(!ui::peerCursorPlacement({}, Edge::Left, 0.5) && !ui::peerCursorPlacement({QRect{}}, Edge::Right, 0.5),
            "missing screens invented a cursor position");
    for (const auto position : {std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity(),
                                std::numeric_limits<double>::quiet_NaN()})
        require(!ui::peerCursorPlacement({screen}, Edge::Top, position), "nonfinite position was accepted");
}

void multiScreenCursor() {
    const QRect left(0, 0, 100, 100), right(100, 0, 100, 100);
    for (const auto& screens : {QVector<QRect>{left, right}, QVector<QRect>{right, left}}) {
        const auto enterLeft = ui::peerCursorPlacement(screens, Edge::Left, 0.5);
        const auto enterRight = ui::peerCursorPlacement(screens, Edge::Right, 0.5);
        require(enterLeft && enterLeft->screen == left && enterLeft->cursor == QPoint(2, 49) && enterRight &&
                    enterRight->screen == right && enterRight->cursor == QPoint(197, 49),
                "adjacent monitor seam was treated as an exterior horizontal edge");
        require(ui::peerCursorPlacement(screens, Edge::Top, 0.75)->cursor == QPoint(149, 2) &&
                    ui::peerCursorPlacement(screens, Edge::Bottom, 0.75)->cursor == QPoint(149, 97),
                "vertical entry did not use total desktop width");
    }
    const QRect below(0, 100, 100, 100);
    require(ui::peerCursorPlacement({below, left}, Edge::Top, 0.5)->screen == left &&
                ui::peerCursorPlacement({left, below}, Edge::Bottom, 0.5)->screen == below,
            "stacked monitor seam was treated as an exterior vertical edge");
    const QRect gap(100, 200, 100, 100);
    require(ui::peerCursorPlacement({left, gap}, Edge::Left, 0.5)->cursor == QPoint(2, 99) &&
                ui::peerCursorPlacement({left, gap}, Edge::Left, 0.502)->cursor == QPoint(102, 200),
            "gap nearest-screen selection or primary clamping changed");
    const QRect detached(200, 0, 100, 100);
    require(ui::peerCursorPlacement({detached, left}, Edge::Left, 0.5)->screen == detached &&
                ui::peerCursorPlacement({left, detached}, Edge::Left, 0.5)->screen == left,
            "equal-distance screen selection no longer retains input order");
    const QRect negative(-200, -100, 100, 100);
    const auto placed = ui::peerCursorPlacement({negative, QRect(-100, -100, 100, 100)}, Edge::Right, 1.0);
    require(placed && placed->cursor == QPoint(-3, -1) && placed->total == QRect(-200, -100, 200, 100),
            "negative multi-screen origin changed");
}

void dragGeometry() {
    const QRect local(200, 200, 100, 100);
    const QSize peer(40, 20);
    const std::array<QPoint, 4> anchors{QPoint(138, 239), QPoint(322, 239), QPoint(229, 158), QPoint(229, 322)};
    for (int side = 0; side < 4; ++side) {
        const auto result = ui::peerDragPlacement(local, peer, anchors[side], Edge::Bottom);
        require(result.snapped && result.topLeft == anchors[side] && result.highlightedSide == side,
                "drag anchor geometry changed");
    }
    const auto boundary = ui::peerDragPlacement(local, peer, anchors[0] - QPoint(120, 0), Edge::Bottom);
    const auto outside = ui::peerDragPlacement(local, peer, anchors[0] - QPoint(121, 0), Edge::Bottom);
    require(boundary.snapped && boundary.topLeft == anchors[0] && !outside.snapped &&
                outside.topLeft == anchors[0] - QPoint(121, 0) && outside.highlightedSide == Edge::Bottom,
            "inclusive 120px snap threshold or free drag fallback changed");
    const auto tie = ui::peerDragPlacement(QRect(0, 0, 1, 1), QSize(1, 1), QPoint(0, 0), Edge::Bottom);
    require(tie.snapped && tie.highlightedSide == Edge::Left,
            "equal-distance drag anchors no longer retain left-first order");
    for (int x = -100; x <= 600; x += 13) {
        for (int y = -100; y <= 600; y += 17) {
            const QPoint free(x, y);
            int best = 0;
            qint64 bestDistance = std::numeric_limits<qint64>::max();
            for (int side = 0; side < 4; ++side) {
                const qint64 dx = free.x() - anchors[side].x(), dy = free.y() - anchors[side].y();
                const auto distance = dx * dx + dy * dy;
                if (distance < bestDistance) {
                    bestDistance = distance;
                    best = side;
                }
            }
            const auto result = ui::peerDragPlacement(local, peer, free, Edge::Bottom);
            const bool snapped = bestDistance <= 120 * 120;
            require(result.snapped == snapped && result.topLeft == (snapped ? anchors[best] : free) &&
                        result.highlightedSide == (snapped ? best : Edge::Bottom),
                    "drag placement differs from independent distance model");
        }
    }
    const QPoint far(std::numeric_limits<int>::max(), std::numeric_limits<int>::min());
    const auto distant = ui::peerDragPlacement(local, peer, far, Edge::Top);
    require(!distant.snapped && distant.topLeft == far && distant.highlightedSide == Edge::Top,
            "distant drag overflowed and falsely snapped");
}
}  // namespace

int main() {
    try {
        independentPeerAssignments();
        preferencesAndDirections();
        singleScreenCursor();
        multiScreenCursor();
        dragGeometry();
    } catch (const std::exception& error) {
        std::cerr << "Peer placement test failed: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
