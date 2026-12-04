#include "logi/flow/ui/PeerPlacement.hpp"

#include "logi/flow/ui/DaemonStatusModel.hpp"
#include "logi/flow/ui/EdgeDetector.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace logi::flow::ui {

bool PeerPlacements::assign(const QString& peerId, std::optional<int> value) {
    if (peerId.isEmpty() || (value && (*value < 0 || *value > 3)))
        return false;
    if (value) {
        const auto occupant = peerAt(*value);
        if (!occupant.isEmpty() && occupant != peerId)
            return false;
    }
    if (side(peerId) == value)
        return true;
    if (value)
        _sides.insert(peerId, *value);
    else
        _sides.remove(peerId);
    ++_generation;
    return true;
}

void PeerPlacements::retain(const QStringList& peerIds) {
    for (auto it = _sides.begin(); it != _sides.end();) {
        if (!peerIds.contains(it.key())) {
            it = _sides.erase(it);
            ++_generation;
        } else
            ++it;
    }
}

std::optional<int> PeerPlacements::side(const QString& peerId) const {
    const auto it = _sides.constFind(peerId);
    return it == _sides.cend() ? std::nullopt : std::optional(it.value());
}

QString PeerPlacements::peerAt(int value) const {
    for (auto it = _sides.cbegin(); it != _sides.cend(); ++it)
        if (it.value() == value)
            return it.key();
    return {};
}

QVector<int> PeerPlacements::sides() const {
    QVector<int> result;
    for (auto value : _sides)
        result.append(value);
    std::ranges::sort(result);
    return result;
}

QString serializePeerPlacement(std::optional<int> side) {
    if (!side)
        return "auto";
    switch (*side) {
        case EdgeDetector::Left:
            return "left";
        case EdgeDetector::Right:
            return "right";
        case EdgeDetector::Top:
            return "top";
        case EdgeDetector::Bottom:
            return "bottom";
        default:
            return "auto";
    }
}

std::optional<int> parsePeerPlacement(const QString& value) {
    if (value == "left")
        return EdgeDetector::Left;
    if (value == "right")
        return EdgeDetector::Right;
    if (value == "top")
        return EdgeDetector::Top;
    if (value == "bottom")
        return EdgeDetector::Bottom;
    return std::nullopt;
}

std::optional<int> resolvePeerPlacement(std::optional<int> preferredSide, std::optional<int> flowDirection,
                                        std::optional<HorizontalPeerSide> inferredSide) {
    if (preferredSide)
        return preferredSide;
    if (flowDirection)
        return *flowDirection == EdgeDetector::Reverse ? EdgeDetector::Left : EdgeDetector::Right;
    if (!inferredSide)
        return std::nullopt;
    return *inferredSide == HorizontalPeerSide::Left ? EdgeDetector::Left : EdgeDetector::Right;
}

int placementSideFromPoint(const QPoint& point, const QPoint& center) {
    const double dx = static_cast<double>(point.x()) - center.x();
    const double dy = static_cast<double>(point.y()) - center.y();
    if (std::abs(dx) >= std::abs(dy))
        return dx < 0 ? EdgeDetector::Left : EdgeDetector::Right;
    return dy < 0 ? EdgeDetector::Top : EdgeDetector::Bottom;
}

std::optional<PeerCursorPlacement> peerCursorPlacement(const QVector<QRect>& geometries, int placementSide,
                                                       double pos) {
    if (!std::isfinite(pos))
        return std::nullopt;
    QVector<QRect> screens;
    QRect total;
    for (const auto& geometry : geometries) {
        if (!geometry.isValid() || geometry.isEmpty())
            continue;
        screens.append(geometry);
        total = total.isValid() ? total.united(geometry) : geometry;
    }
    if (total.isEmpty())
        return std::nullopt;
    pos = std::clamp(pos, 0.0, 1.0);
    const bool horizontalPlacement = placementSide == EdgeDetector::Left || placementSide == EdgeDetector::Right;
    const bool enterFromLeft = placementSide == EdgeDetector::Left;
    const bool enterFromTop = placementSide == EdgeDetector::Top;
    const int desiredPrimary =
        horizontalPlacement
            ? total.top() + static_cast<int>(pos * static_cast<double>(std::max(1, total.height() - 1)))
            : total.left() + static_cast<int>(pos * static_cast<double>(std::max(1, total.width() - 1)));
    auto hasScreenAt = [&screens](const QPoint& point) {
        return std::ranges::any_of(screens, [&point](const QRect& screen) { return screen.contains(point); });
    };
    auto primaryDistance = [desiredPrimary, horizontalPlacement](const QRect& screen) {
        if (horizontalPlacement) {
            if (desiredPrimary < screen.top())
                return screen.top() - desiredPrimary;
            if (desiredPrimary > screen.bottom())
                return desiredPrimary - screen.bottom();
        } else {
            if (desiredPrimary < screen.left())
                return screen.left() - desiredPrimary;
            if (desiredPrimary > screen.right())
                return desiredPrimary - screen.right();
        }
        return 0;
    };
    QRect targetScreen;
    int bestDistance = 0;
    for (const QRect& screen : screens) {
        const QPoint outside = horizontalPlacement ? QPoint(enterFromLeft ? screen.left() - 1 : screen.right() + 1,
                                                            std::clamp(desiredPrimary, screen.top(), screen.bottom()))
                                                   : QPoint(std::clamp(desiredPrimary, screen.left(), screen.right()),
                                                            enterFromTop ? screen.top() - 1 : screen.bottom() + 1);
        if (hasScreenAt(outside))
            continue;
        const int distance = primaryDistance(screen);
        if (!targetScreen.isValid() || distance < bestDistance) {
            targetScreen = screen;
            bestDistance = distance;
        }
    }
    if (!targetScreen.isValid()) {
        for (const QRect& screen : screens) {
            const int distance = primaryDistance(screen);
            if (!targetScreen.isValid() || distance < bestDistance) {
                targetScreen = screen;
                bestDistance = distance;
            }
        }
    }
    if (!targetScreen.isValid())
        return std::nullopt;
    constexpr int margin = 2;
    int x = 0;
    int y = 0;
    if (horizontalPlacement) {
        x = enterFromLeft ? targetScreen.left() + margin : targetScreen.right() - margin;
        y = std::clamp(desiredPrimary, targetScreen.top(), targetScreen.bottom());
    } else {
        x = std::clamp(desiredPrimary, targetScreen.left(), targetScreen.right());
        y = enterFromTop ? targetScreen.top() + margin : targetScreen.bottom() - margin;
    }
    return PeerCursorPlacement{QPoint(x, y), targetScreen, total, pos};
}

PeerDragPlacement peerDragPlacement(const QRect& localRect, const QSize& peerSize, const QPoint& freePos,
                                    int fallbackSide) {
    constexpr int gap = 22;
    struct Anchor {
        int side;
        QPoint topLeft;
    };
    const std::array<Anchor, 4> anchors{{
        {EdgeDetector::Left,
         QPoint(localRect.left() - gap - peerSize.width(), localRect.center().y() - peerSize.height() / 2)},
        {EdgeDetector::Right, QPoint(localRect.right() + 1 + gap, localRect.center().y() - peerSize.height() / 2)},
        {EdgeDetector::Top,
         QPoint(localRect.center().x() - peerSize.width() / 2, localRect.top() - gap - peerSize.height())},
        {EdgeDetector::Bottom, QPoint(localRect.center().x() - peerSize.width() / 2, localRect.bottom() + 1 + gap)},
    }};
    double bestDistance = std::numeric_limits<double>::max();
    Anchor bestAnchor = anchors[0];
    for (const Anchor& anchor : anchors) {
        // Widen before subtraction/squaring: distant global/drag coordinates
        // must not overflow the old signed-int distance calculation.
        const double dx = static_cast<double>(freePos.x()) - anchor.topLeft.x();
        const double dy = static_cast<double>(freePos.y()) - anchor.topLeft.y();
        const double distance = dx * dx + dy * dy;
        if (distance < bestDistance) {
            bestDistance = distance;
            bestAnchor = anchor;
        }
    }
    constexpr int kSnapDistancePx = 120;
    const bool shouldSnap = bestDistance <= kSnapDistancePx * kSnapDistancePx;
    return {shouldSnap ? bestAnchor.topLeft : freePos, shouldSnap ? bestAnchor.side : fallbackSide, shouldSnap};
}

}  // namespace logi::flow::ui
