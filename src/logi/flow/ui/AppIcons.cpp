#include "logi/flow/ui/AppIcons.hpp"

#include <QColor>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPixmap>

#include <array>

namespace logi::flow::ui {
namespace {

QPainterPath mouseSilhouettePath(qreal dy) {
    QPainterPath path;
    path.moveTo(64.0, 20.0 + dy);
    path.cubicTo(79.0, 20.0 + dy, 88.0, 29.0 + dy, 88.0, 45.0 + dy);
    path.lineTo(87.0, 74.0 + dy);
    path.cubicTo(86.0, 90.0 + dy, 77.0, 101.0 + dy, 64.0, 101.0 + dy);
    path.cubicTo(51.0, 101.0 + dy, 42.0, 90.0 + dy, 41.0, 74.0 + dy);
    path.lineTo(40.0, 45.0 + dy);
    path.cubicTo(40.0, 29.0 + dy, 49.0, 20.0 + dy, 64.0, 20.0 + dy);
    path.closeSubpath();
    return path;
}

QPixmap renderAppIconPixmap(int size) {
    QPixmap pixmap(size, size);
    pixmap.fill(Qt::transparent);

    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.scale(static_cast<qreal>(size) / 128.0, static_cast<qreal>(size) / 128.0);

    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor("#0f3833"));
    painter.drawRoundedRect(QRectF(10.0, 12.0, 108.0, 108.0), 24.0, 24.0);

    QPainterPath tileClip;
    tileClip.addRoundedRect(QRectF(10.0, 8.0, 108.0, 108.0), 24.0, 24.0);
    painter.save();
    painter.setClipPath(tileClip);
    painter.fillRect(QRectF(10.0, 8.0, 54.0, 108.0), QColor("#1e6e63"));
    painter.fillRect(QRectF(64.0, 8.0, 54.0, 108.0), QColor("#16544c"));
    painter.fillRect(QRectF(62.2, 8.0, 3.6, 108.0), QColor("#7ddbc9"));
    painter.restore();

    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(QColor(255, 255, 255, 34), 1.5));
    painter.drawRoundedRect(QRectF(10.75, 8.75, 106.5, 106.5), 23.25, 23.25);

    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(8, 33, 30, 102));
    painter.drawPath(mouseSilhouettePath(4.0));

    painter.setBrush(QColor("#c2cdc9"));
    painter.drawPath(mouseSilhouettePath(2.5));

    const QPainterPath mouseClip = mouseSilhouettePath(0.0);
    painter.save();
    painter.setClipPath(mouseClip);
    painter.fillRect(QRectF(38.0, 18.0, 52.0, 86.0), QColor("#eff3f1"));
    painter.fillRect(QRectF(38.0, 18.0, 52.0, 36.0), QColor("#ffffff"));
    painter.setPen(QPen(QColor("#ced8d4"), 1.8));
    painter.drawLine(QPointF(64.0, 20.0), QPointF(64.0, 54.0));
    painter.drawLine(QPointF(39.0, 54.0), QPointF(89.0, 54.0));
    painter.restore();

    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor("#24312f"));
    painter.drawRoundedRect(QRectF(59.5, 30.0, 9.0, 16.5), 4.5, 4.5);
    painter.setBrush(QColor("#4a5e5b"));
    painter.drawRoundedRect(QRectF(62.0, 32.5, 4.0, 5.0), 2.0, 2.0);

    painter.setBrush(QColor("#1e6e63"));
    painter.drawRoundedRect(QRectF(58.0, 71.0, 12.0, 3.6), 1.8, 1.8);

    painter.end();
    return pixmap;
}

QPixmap renderTrayIconPixmap(TrayIconState state, int size) {
    QPixmap pixmap(size, size);
    pixmap.fill(Qt::transparent);

    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.scale(static_cast<qreal>(size) / 24.0, static_cast<qreal>(size) / 24.0);

    const QColor lineColor = state == TrayIconState::Connected ? QColor("#57d1ba")
                             : state == TrayIconState::Paused  ? QColor("#666c7a")
                                                               : QColor("#8f96a6");
    const QColor mouseColor = state == TrayIconState::Connected ? QColor("#f4f6fa")
                              : state == TrayIconState::Paused  ? QColor("#7c8291")
                                                                : QColor("#cfd4df");

    painter.setPen(QPen(lineColor, 2.0, Qt::SolidLine, Qt::RoundCap));
    painter.drawLine(QPointF(12.0, 2.0), QPointF(12.0, 4.4));
    painter.drawLine(QPointF(12.0, 19.6), QPointF(12.0, 22.0));

    if (state == TrayIconState::Connected) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(mouseColor);
        painter.drawRoundedRect(QRectF(7.2, 5.4, 9.6, 13.2), 4.8, 4.8);
        painter.setCompositionMode(QPainter::CompositionMode_Clear);
        painter.setBrush(Qt::transparent);
        painter.drawRoundedRect(QRectF(10.8, 7.6, 2.4, 4.0), 1.2, 1.2);
        painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
    } else {
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(mouseColor, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.drawRoundedRect(QRectF(7.4, 5.6, 9.2, 12.8), 4.6, 4.6);
        if (state == TrayIconState::Disconnected) {
            painter.setPen(QPen(mouseColor, 1.6, Qt::SolidLine, Qt::RoundCap));
            painter.drawLine(QPointF(12.0, 8.2), QPointF(12.0, 10.8));
        } else {
            painter.setCompositionMode(QPainter::CompositionMode_Clear);
            painter.setPen(QPen(Qt::transparent, 3.6, Qt::SolidLine, Qt::RoundCap));
            painter.drawLine(QPointF(4.0, 20.0), QPointF(20.0, 4.0));
            painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
            painter.setPen(QPen(QColor("#d5d9e2"), 2.0, Qt::SolidLine, Qt::RoundCap));
            painter.drawLine(QPointF(4.0, 20.0), QPointF(20.0, 4.0));
        }
    }

    painter.end();
    return pixmap;
}

}

QIcon appIcon() {
    QIcon icon;
    for (const int size : std::array{16, 24, 32, 48, 64, 128, 256})
        icon.addPixmap(renderAppIconPixmap(size));
    return icon;
}

QIcon trayStatusIcon(TrayIconState state) {
    QIcon icon;
    for (const int size : std::array{16, 22, 24, 32, 48, 64})
        icon.addPixmap(renderTrayIconPixmap(state, size));
    return icon;
}

}
