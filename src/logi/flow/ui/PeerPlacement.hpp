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

[[nodiscard]] QString serializePeerPlacement(std::optional<int> side);
[[nodiscard]] std::optional<int> parsePeerPlacement(const QString& value);
[[nodiscard]] std::optional<int> resolvePeerPlacement(std::optional<int> preferredSide,
                                                      std::optional<int> flowDirection,
                                                      std::optional<HorizontalPeerSide> inferredSide);
[[nodiscard]] int placementSideFromPoint(const QPoint& point, const QPoint& center);

class PeerPlacements {
public:
    bool assign(const QString& peerId, std::optional<int> value);
    void retain(const QStringList& peerIds);
    [[nodiscard]] std::optional<int> side(const QString& peerId) const;
    [[nodiscard]] QString peerAt(int value) const;
    [[nodiscard]] quint64 generation() const { return _generation; }
    [[nodiscard]] QVector<int> sides() const;

private:
    QMap<QString, int> _sides;
    quint64 _generation{0};
};

struct PeerCursorPlacement {
    QPoint cursor;
    QRect screen;
    QRect total;
    double position{0};
};

[[nodiscard]] std::optional<PeerCursorPlacement> peerCursorPlacement(const QVector<QRect>& geometries,
                                                                     int placementSide, double position);

struct PeerDragPlacement {
    QPoint topLeft;
    int highlightedSide{0};
    bool snapped{false};
};

[[nodiscard]] PeerDragPlacement peerDragPlacement(const QRect& localRect, const QSize& peerSize,
                                                  const QPoint& freePosition, int fallbackSide);

}
