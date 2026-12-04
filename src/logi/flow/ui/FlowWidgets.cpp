// SPDX-License-Identifier: GPL-2.0-or-later

#include "logi/flow/ui/FlowWidgets.hpp"

#include "logi/flow/ui/EdgeDetector.hpp"

#include <QApplication>
#include <QColor>
#include <QCoreApplication>
#include <QEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPen>
#include <QPixmap>
#include <QSizePolicy>

#include <algorithm>
#include <cmath>
#include <utility>

namespace logi::flow::ui {

void applyStyleSheetIfChanged(QWidget* widget, const QString& styleSheet) {
    if (widget && widget->styleSheet() != styleSheet)
        widget->setStyleSheet(styleSheet);
}

void applyDarkWindowPalette() {
    // Qt Wayland's native bradient decoration reads the application palette,
    // not the central widget stylesheet. Keep the standard window manager
    // controls/move/resize behavior instead of replacing them with a fake frame.
    QPalette palette = QApplication::palette();
    palette.setColor(QPalette::Window, QColor("#12171b"));
    palette.setColor(QPalette::WindowText, QColor("#edf2f5"));
    palette.setColor(QPalette::Base, QColor("#171d21"));
    palette.setColor(QPalette::AlternateBase, QColor("#1b2226"));
    palette.setColor(QPalette::Text, QColor("#edf2f5"));
    palette.setColor(QPalette::Button, QColor("#242d32"));
    palette.setColor(QPalette::ButtonText, QColor("#edf2f5"));
    palette.setColor(QPalette::Light, QColor("#3d4c55"));
    palette.setColor(QPalette::Midlight, QColor("#2b363d"));
    palette.setColor(QPalette::Mid, QColor("#34434b"));
    palette.setColor(QPalette::Dark, QColor("#0b1013"));
    palette.setColor(QPalette::Shadow, QColor("#090d10"));
    palette.setColor(QPalette::Highlight, QColor("#14d7cf"));
    palette.setColor(QPalette::HighlightedText, QColor("#091313"));
    palette.setColor(QPalette::ToolTipBase, QColor("#232825"));
    palette.setColor(QPalette::ToolTipText, QColor("#f1f4ee"));
    for (auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText})
        palette.setColor(QPalette::Disabled, role, QColor("#a5aea7"));
    QApplication::setPalette(palette);
}

QIcon settingsIcon() {
    // A small vector-painted gear avoids font-dependent Unicode glyphs or a
    // new image/theme dependency. Render at 2x for crisp high-DPI display.
    QPixmap pixmap(48, 48);
    pixmap.setDevicePixelRatio(2);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    QPainterPath gear;
    constexpr double pi = 3.14159265358979323846;
    for (int i = 0; i < 32; ++i) {
        const double angle = i * 2 * pi / 32;
        const double radius = (i % 4 == 1 || i % 4 == 2) ? 10.5 : 8;
        const QPointF point(12 + radius * std::cos(angle), 12 + radius * std::sin(angle));
        if (i == 0)
            gear.moveTo(point);
        else
            gear.lineTo(point);
    }
    gear.closeSubpath();
    gear.addEllipse(QPointF(12, 12), 3.5, 3.5);
    gear.setFillRule(Qt::OddEvenFill);
    painter.fillPath(gear, QColor("#d7e1e5"));
    painter.end();
    return QIcon(pixmap);
}

QString mainWindowStyleSheet() {
    return QStringLiteral(
        "#root, #scrollContent, #settingsWindow { background: #12171b; color: #edf2f5; }"
        "QLabel { color: #edf2f5; }"
        "QScrollArea { background: transparent; border: none; }"
        "QScrollBar:vertical { background: #12171b; width: 10px; margin: 2px; }"
        "QScrollBar::handle:vertical { background: #4d5c63; border-radius: 3px; min-height: 30px; }"
        "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0px; }"
        "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }"
        "QCheckBox { color: #ecefe8; font-size: 14px; spacing: 10px; }"
        "QCheckBox:disabled { color: #a5aea7; }"
        "QComboBox { background: #202523; color: #f1f4ee; border: 1px solid #58635c; "
        "border-radius: 8px; padding: 8px 36px 8px 12px; font-size: 14px; min-height: 22px; }"
        "QComboBox:hover { border-color: #8b9b91; }"
        "QComboBox:focus { border: 1px solid #2ad7cd; }"
        "QComboBox:disabled { background: #1b1f1d; color: #a5aea7; border-color: #424c45; }"
        "QComboBox::drop-down { width: 28px; border-left: 1px solid #58635c; }"
        "QComboBox::down-arrow { image: none; }"
        "QComboBox QAbstractItemView { background: #202523; color: #f1f4ee; "
        "selection-background-color: #14d7cf; selection-color: #091313; border: 1px solid #69736d; }"
        "QToolTip { background: #232825; color: #f1f4ee; border: 1px solid #69736d; padding: 6px; }"
        "#pageTitle { font-size: 28px; font-weight: 700; color: #fbfbf8; }"
        "#pageSubtitle { font-size: 13px; color: #b1bec6; }"
        "#statusPill { background: #222423; border: 1px solid #2e3130; border-radius: 16px; "
        "padding: 8px 14px; color: #d5d8d1; font-weight: 600; }"
        "#flowToggle { color: #ecefe8; font-weight: 700; }"
        "QPushButton { min-height: 22px; border-radius: 8px; padding: 8px 14px; border: 1px solid #50616a; "
        "background: #242d32; color: #edf2f5; font-weight: 600; }"
        "QPushButton:hover { background: #303d43; border-color: #8b9da5; }"
        "QPushButton:focus { border-color: #2ad7cd; }"
        "QPushButton:disabled { color: #a5aea7; background: #1b2226; border-color: #3c484f; }"
        "#settingsButton { padding: 8px; }"
        "#ghostButton { border-radius: 8px; padding: 8px 14px; border: 1px solid #50616a; "
        "background: #1d1f1f; color: #ecefe8; font-weight: 600; }"
        "#ghostButton:hover { background: #232626; }"
        "#ghostButton:focus { border-color: #2ad7cd; }"
        "#ghostButton:disabled { background: #1b1f1d; color: #a5aea7; border-color: #424c45; }"
        "#accentButton { border-radius: 14px; padding: 10px 18px; border: none; "
        "background: #14d7cf; color: #081312; font-weight: 700; }"
        "#accentButton:hover { background: #1ce4dc; }"
        "#connectionButton { border-radius: 8px; border: 1px solid #2ad7cd; background: #163332; color: #9ff4ed; "
        "font-size: 13px; font-weight: 700; padding: 6px 12px; min-width: 92px; }"
        "#connectionButton:hover { background: #1b403f; }"
        "#disconnectButton { border-radius: 8px; border: 1px solid #72575a; background: #292226; color: #f0c5c8; "
        "font-size: 12px; font-weight: 600; padding: 6px 10px; }"
        "#disconnectButton:hover { border-color: #df9b9e; color: #ffe0e2; background: #42292f; }"
        "#disconnectButton:disabled { color: #777d79; border-color: #2d3130; background: #171919; }"
        "#summaryBand, #flowCanvas, #logPanel, #edgeControls { background: #1b2226; border: 1px solid #364249; "
        "border-radius: 12px; }"
        "#settingsRow, #serviceRow { background: transparent; border: none; }"
        "#sectionTitle { font-size: 17px; font-weight: 700; color: #f7f7f4; }"
        "#connectionTitle { font-size: 22px; font-weight: 700; color: #f4f8f9; }"
        "#channelPill { color: #bdebe4; background: #233936; border: 1px solid #44655d; "
        "border-radius: 6px; padding: 5px 9px; font-size: 12px; }"
        "#eyebrow { color: #b0c5cd; font-size: 10px; font-weight: 700; }"
        "#edgeStatus { color: #e4eeef; font-size: 14px; }"
        "#fieldLabel { color: #c3ced3; font-size: 14px; font-weight: 600; }"
        "#metricValue { font-size: 17px; font-weight: 700; color: #fcfcfa; }"
        "#metricMeta { font-size: 12px; color: #b1bec6; }"
        "#peerCardMuted, #hostCardAccent { border-radius: 10px; }"
        "#peerCardMuted { background: #171d21; color: #f6f6f4; border: 1px solid #53616b; }"
        "#peerCardMuted[dragging=\"true\"] { background: #0f1414; border: 2px solid #2ad7cd; }"
        "#hostCardAccent { background: #173731; color: #effaf6; border: 1px solid #4c9c8c; }"
        "#peerCardMuted #hostCardTitle, #peerCardMuted #hostCardState { color: #f6f6f4; }"
        "#hostCardAccent #hostCardTitle, #hostCardAccent #hostCardState { color: #effaf6; }"
        "#hostCardRole { color: #afc0c9; font-size: 10px; font-weight: 700; }"
        "#hostCardAccent #hostCardRole { color: #a4e7d9; }"
        "#hostCardTitle { font-size: 16px; font-weight: 700; }"
        "#hostCardDetail { font-size: 12px; font-weight: 500; color: rgba(255,255,255,0.72); min-height: 0px; }"
        "#hostCardAccent #hostCardDetail { color: #bde4db; }"
        "#hostCardState { border: 1px solid rgba(255,255,255,0.75); border-radius: 2px; padding: 4px 8px; "
        "font-size: 11px; font-weight: 700; min-width: 92px; }"
        "#hostCardAccent #hostCardState { border-color: #60968a; }"
        "#connectionLine { background: #d6d8d4; border: none; }"
        "#logView { background: #111313; border: 1px solid #232625; border-radius: 8px; color: #d6dbd3; "
        "padding: 10px; font-family: 'SF Mono', 'Monospace'; font-size: 12px; }"
        "QMenu { background: #20292e; color: #edf2f5; border: 1px solid #50616a; padding: 6px; }"
        "QMenu::item { padding: 8px 20px; }"
        "QMenu::item:selected { background: #234c46; color: #eafff9; }");
}

QString peerBadgeStyle(bool active) {
    return active ? QStringLiteral("color: #9ff4ed; border-color: #5da69f;")
                  : QStringLiteral("color: #b1bec6; border-color: #687780;");
}

QString edgeSideDisplayName(int side) {
    switch (side) {
        case EdgeDetector::Left:
            return QCoreApplication::translate("MainWindow", "left");
        case EdgeDetector::Right:
            return QCoreApplication::translate("MainWindow", "right");
        case EdgeDetector::Top:
            return QCoreApplication::translate("MainWindow", "top");
        case EdgeDetector::Bottom:
            return QCoreApplication::translate("MainWindow", "bottom");
        default:
            return QCoreApplication::translate("MainWindow", "unknown");
    }
}

QString formatPeerStateBadge(bool daemonAvailable, bool enabled, bool connected, bool paired, bool ready,
                             bool hasIdentity) {
    if (!daemonAvailable)
        return QCoreApplication::translate("MainWindow", "STATUS UNKNOWN");
    if (!enabled)
        return QCoreApplication::translate("MainWindow", "DISABLED");
    if (connected) {
        if (!paired)
            return QCoreApplication::translate("MainWindow", "PAIRING");
        return ready ? QCoreApplication::translate("MainWindow", "CONNECTED")
                     : QCoreApplication::translate("MainWindow", "CONNECTING");
    }
    if (paired)
        return QCoreApplication::translate("MainWindow", "OFFLINE · PAIRED");
    return hasIdentity ? QCoreApplication::translate("MainWindow", "OFFLINE")
                       : QCoreApplication::translate("MainWindow", "NOT PAIRED");
}

void DarkComboBox::paintEvent(QPaintEvent* event) {
    QComboBox::paintEvent(event);
    // Native arrows can disappear when a light desktop theme meets our
    // dark stylesheet. Keep only the caret custom; popup/input behavior is Qt's.
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(
        QPen(isEnabled() ? QColor("#d8e0d9") : QColor("#a5aea7"), 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    const qreal x = width() - 15.0;
    const qreal y = height() / 2.0;
    const QPointF points[]{{x - 4, y - 2}, {x, y + 2}, {x + 4, y - 2}};
    painter.drawPolyline(points, 3);
}

DraggableHostCard::DraggableHostCard(QWidget* parent) : QFrame(parent) {
    setCursor(Qt::OpenHandCursor);
}

void DraggableHostCard::setPressCallback(PressCallback callback) {
    _press_callback = std::move(callback);
}
void DraggableHostCard::setPreviewCallback(PreviewCallback callback) {
    _preview_callback = std::move(callback);
}
void DraggableHostCard::setDropCallback(DropCallback callback) {
    _drop_callback = std::move(callback);
}
void DraggableHostCard::setEndCallback(EndCallback callback) {
    _end_callback = std::move(callback);
}

void DraggableHostCard::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) {
        _press_pos = event->pos();
        _pressed = true;
        _dragging = false;
        setCursor(Qt::ClosedHandCursor);
        if (_press_callback)
            _press_callback(event->globalPos());
        event->accept();
        return;
    }
    QFrame::mousePressEvent(event);
}

void DraggableHostCard::mouseMoveEvent(QMouseEvent* event) {
    if (_pressed && (event->buttons() & Qt::LeftButton) != 0) {
        if ((event->pos() - _press_pos).manhattanLength() >= QApplication::startDragDistance())
            _dragging = true;
        if (_dragging && _preview_callback)
            _preview_callback(event->globalPos());
        event->accept();
        return;
    }
    QFrame::mouseMoveEvent(event);
}

void DraggableHostCard::mouseReleaseEvent(QMouseEvent* event) {
    if (!_pressed || event->button() != Qt::LeftButton) {
        QFrame::mouseReleaseEvent(event);
        return;
    }
    const bool dropped = _dragging;
    _pressed = _dragging = false;
    setCursor(Qt::OpenHandCursor);
    if (dropped && _drop_callback)
        _drop_callback(event->globalPos());
    if (_end_callback)
        _end_callback();
    event->accept();
}

bool DraggableHostCard::event(QEvent* event) {
    if (_pressed && (event->type() == QEvent::Hide || event->type() == QEvent::UngrabMouse)) {
        _pressed = _dragging = false;
        setCursor(Qt::OpenHandCursor);
        if (_end_callback)
            _end_callback();
    }
    return QFrame::event(event);
}

ToggleSwitch::ToggleSwitch(const QString& text, QWidget* parent) : QCheckBox(text, parent) {
    setCursor(Qt::PointingHandCursor);
    setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
}

QSize ToggleSwitch::sizeHint() const {
    constexpr int trackWidth = 46;
    constexpr int trackHeight = 24;
    constexpr int labelGap = 10;
    const int labelWidth = fontMetrics().horizontalAdvance(text());
    return {trackWidth + labelGap + labelWidth + 6, std::max(trackHeight, fontMetrics().height()) + 4};
}

QSize ToggleSwitch::minimumSizeHint() const {
    return sizeHint();
}

bool ToggleSwitch::hitButton(const QPoint& position) const {
    return rect().contains(position);
}

void ToggleSwitch::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);

    constexpr int trackWidth = 46;
    constexpr int trackHeight = 24;
    constexpr int thumbSize = 20;
    constexpr int labelGap = 10;
    constexpr int margin = 2;

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const QRect trackRect(0, (height() - trackHeight) / 2, trackWidth, trackHeight);
    const QColor trackColor = !isEnabled() ? QColor("#303634") : isChecked() ? QColor("#14d7cf") : QColor("#222725");
    const QColor trackBorder = isChecked() && isEnabled() ? QColor("#14d7cf") : QColor("#69736d");
    const QColor thumbColor = isChecked() && isEnabled() ? QColor("#091313") : QColor("#b8c0ba");
    const QRect thumbRect(isChecked() ? trackRect.right() - thumbSize - margin + 1 : trackRect.left() + margin,
                          trackRect.top() + margin, thumbSize, thumbSize);

    painter.setPen(QPen(trackBorder, 1));
    painter.setBrush(trackColor);
    painter.drawRoundedRect(trackRect, trackHeight / 2.0, trackHeight / 2.0);

    painter.setPen(Qt::NoPen);
    painter.setBrush(thumbColor);
    painter.drawEllipse(thumbRect);

    const QRect textRect(trackRect.right() + 1 + labelGap, 0, width() - trackRect.width() - labelGap, height());
    painter.setPen(isEnabled() ? QColor("#ecefe8") : QColor("#a5aea7"));
    painter.setFont(font());
    painter.drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft, text());
    if (hasFocus()) {
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(QColor("#2ad7cd"), 1, Qt::DashLine));
        painter.drawRoundedRect(rect().adjusted(0, 0, -1, -1), 4, 4);
    }
}

}  // namespace logi::flow::ui
