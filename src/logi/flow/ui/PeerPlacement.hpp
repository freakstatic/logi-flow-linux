#pragma once

#include <QMap>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QVector>

#include <optional>

namespace logi::flow::ui {

enum class HorizontalPeerSide;

// Side/direction values use the existing EdgeDetector enums. These functions
// operate on values only: no screens, cursor, settings, widgets or input devices.
[[nodiscard]] QString serializePeerPlacement(std::optional<int> side);
[[nodiscard]] std::optional<int> parsePeerPlacement(const QString& value);
[[nodiscard]] std::optional<int> resolvePeerPlacement(std::optional<int> preferredSide,
                                                      std::optional<int> flowDirection,
                                                      std::optional<HorizontalPeerSide> inferredSide);
[[nodiscard]] int placementSideFromPoint(const QPoint& point, const QPoint& center);

// Stable-ID assignments are independent of transport/selection/order. A failed
// assignment leaves the old layout untouched; callers must surface the conflict.
class PeerPlacements {
public:
    bool assign(const QString& peerId, std::optional<int> side);
    void retain(const QStringList& peerIds);
    [[nodiscard]] std::optional<int> side(const QString& peerId) const;
    [[nodiscard]] QString peerAt(int side) const;
    [[nodiscard]] quint64 generation() const { return _generation; }
    [[nodiscard]] QVector<int> sides() const;

private:
    QMap<QString, int> _sides;
    quint64 _generation = 0;
};

struct PeerCursorPlacement {
    QPoint cursor;
    QRect screen;
    QRect total;
    double position = 0;
};

// Preserve exterior-edge selection, input-order tie breaking, clamping and the
// existing two-pixel entry margin. Invalid screens/nonfinite positions are ignored.
[[nodiscard]] std::optional<PeerCursorPlacement> peerCursorPlacement(const QVector<QRect>& screens, int placementSide,
                                                                     double position);

struct PeerDragPlacement {
    QPoint topLeft;
    int highlightedSide = 0;
    bool snapped = false;
};

// Rect, size and free position share widget-local coordinates. fallbackSide is
// computed from the cursor/global reference center by the view; no remapping here.
[[nodiscard]] PeerDragPlacement peerDragPlacement(const QRect& localRect, const QSize& peerSize,
                                                  const QPoint& freePosition, int fallbackSide);

}  // namespace logi::flow::ui
