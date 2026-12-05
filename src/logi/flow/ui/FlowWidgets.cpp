#include "logi/flow/ui/FlowWidgets.hpp"

#include "logi/flow/ui/EdgeDetector.hpp"

#include <QApplication>
#include <QColor>
#include <QCoreApplication>
#include <QEvent>
#include <QHoverEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPen>
#include <QPixmap>
#include <QSizePolicy>
#include <QStyle>
#include <QWindow>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace logi::flow::ui {

void applyStyleSheetIfChanged(QWidget* widget, const QString& styleSheet) {
    if (widget && widget->styleSheet() != styleSheet)
        widget->setStyleSheet(styleSheet);
}

void setDynamicPropertyIfChanged(QWidget* widget, const char* name, const QVariant& value) {
    if (!widget || widget->property(name) == value)
        return;
    widget->setProperty(name, value);
    if (auto* style = widget->style()) {
        style->unpolish(widget);
        style->polish(widget);
    }
    widget->update();
}

void applyDarkWindowPalette() {
    QPalette palette = QApplication::palette();
    palette.setColor(QPalette::Window, QColor("#18181a"));
    palette.setColor(QPalette::WindowText, QColor("#f4f5f7"));
    palette.setColor(QPalette::Base, QColor("#1d1e21"));
    palette.setColor(QPalette::AlternateBase, QColor("#212226"));
    palette.setColor(QPalette::Text, QColor("#f4f5f7"));
    palette.setColor(QPalette::Button, QColor("#27292e"));
    palette.setColor(QPalette::ButtonText, QColor("#f4f5f7"));
    palette.setColor(QPalette::Light, QColor("#42454e"));
    palette.setColor(QPalette::Midlight, QColor("#2f3138"));
    palette.setColor(QPalette::Mid, QColor("#383b44"));
    palette.setColor(QPalette::Dark, QColor("#101012"));
    palette.setColor(QPalette::Shadow, QColor("#0a0a0c"));
    palette.setColor(QPalette::Highlight, QColor("#35b8a3"));
    palette.setColor(QPalette::HighlightedText, QColor("#071714"));
    palette.setColor(QPalette::ToolTipBase, QColor("#26282d"));
    palette.setColor(QPalette::ToolTipText, QColor("#f4f5f7"));
    for (auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText})
        palette.setColor(QPalette::Disabled, role, QColor("#a0a4b0"));
    QApplication::setPalette(palette);
}

QIcon settingsIcon() {
    QPixmap pixmap(48, 48);
    pixmap.setDevicePixelRatio(2);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    QPainterPath gear;
    for (int i = 0; i < 32; ++i) {
        const double angle = i * 2 * std::numbers::pi / 32;
        const double radius = (i % 4 == 1 || i % 4 == 2) ? 10.5 : 8;
        const QPointF point(12 + (radius * std::cos(angle)), 12 + (radius * std::sin(angle)));
        if (i == 0)
            gear.moveTo(point);
        else
            gear.lineTo(point);
    }
    gear.closeSubpath();
    gear.addEllipse(QPointF(12, 12), 3.5, 3.5);
    gear.setFillRule(Qt::OddEvenFill);
    painter.fillPath(gear, QColor("#d5d9e2"));
    painter.end();
    return {pixmap};
}

QIcon activityLogIcon() {
    QPixmap pixmap(48, 48);
    pixmap.setDevicePixelRatio(2);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    const QColor stroke("#d5d9e2");
    painter.setPen(QPen(stroke, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);
    painter.drawRoundedRect(QRectF(4.0, 3.0, 16.0, 18.0), 2.5, 2.5);
    painter.drawLine(QPointF(7.5, 8.0), QPointF(16.5, 8.0));
    painter.drawLine(QPointF(7.5, 12.0), QPointF(16.5, 12.0));
    painter.drawLine(QPointF(7.5, 16.0), QPointF(13.5, 16.0));
    painter.end();
    return {pixmap};
}

QIcon windowMinimizeIcon() {
    QPixmap pixmap(32, 32);
    pixmap.setDevicePixelRatio(2);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(QColor("#c7cbd4"), 1.6, Qt::SolidLine, Qt::RoundCap));
    painter.drawLine(QPointF(3.5, 8.5), QPointF(12.5, 8.5));
    painter.end();
    return {pixmap};
}

QIcon windowMaximizeIcon(bool maximized) {
    QPixmap pixmap(32, 32);
    pixmap.setDevicePixelRatio(2);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(QColor("#c7cbd4"), 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);
    if (maximized) {
        painter.drawRoundedRect(QRectF(5.5, 3.0, 7.5, 7.5), 1.4, 1.4);
        painter.setBrush(QColor("#1d1e21"));
        painter.drawRoundedRect(QRectF(3.0, 5.5, 7.5, 7.5), 1.4, 1.4);
    } else {
        painter.drawRoundedRect(QRectF(3.5, 3.5, 9.0, 9.0), 1.6, 1.6);
    }
    painter.end();
    return {pixmap};
}

QIcon windowCloseIcon() {
    QPixmap pixmap(32, 32);
    pixmap.setDevicePixelRatio(2);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(QColor("#d5d9e2"), 1.6, Qt::SolidLine, Qt::RoundCap));
    painter.drawLine(QPointF(4.0, 4.0), QPointF(12.0, 12.0));
    painter.drawLine(QPointF(12.0, 4.0), QPointF(4.0, 12.0));
    painter.end();
    return {pixmap};
}

QPixmap monitorGlyphPixmap(const QColor& color) {
    QPixmap pixmap(56, 44);
    pixmap.setDevicePixelRatio(2);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(color, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);
    painter.drawRoundedRect(QRectF(3.0, 2.5, 22.0, 14.0), 2.5, 2.5);
    painter.drawLine(QPointF(14.0, 16.5), QPointF(14.0, 19.5));
    painter.drawLine(QPointF(9.5, 19.8), QPointF(18.5, 19.8));
    painter.end();
    return pixmap;
}

QString mainWindowStyleSheet() {
    return QStringLiteral(
        "#root, #scrollContent, #settingsWindow, #activityWindow { background: #18181a; color: #f4f5f7; }"
        "#root { border: 1px solid #101012; border-top-left-radius: 16px; border-top-right-radius: 16px; }"
        "#root[flushFrame=\"true\"] { border: none; border-radius: 0; }"
        "#windowHeaderBar { background: #1d1e21; border: none; border-bottom: 1px solid #34363d; }"
        "#windowHeaderBar { border-top-left-radius: 14px; border-top-right-radius: 14px; "
        "border-top: 1px solid #36373b; }"
        "#windowHeaderBar[flushFrame=\"true\"] { border-top: none; "
        "border-top-left-radius: 0; border-top-right-radius: 0; }"
        "#windowBarTitle { color: #a7acb8; font-size: 12px; font-weight: 600; }"
        "QLabel { color: #f4f5f7; }"
        "QScrollArea { background: transparent; border: none; }"
        "QScrollBar:vertical { background: #18181a; width: 10px; margin: 2px; }"
        "QScrollBar::handle:vertical { background: #484b55; border-radius: 3px; min-height: 30px; }"
        "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0px; }"
        "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }"
        "QCheckBox { color: #f4f5f7; font-size: 14px; spacing: 10px; }"
        "QCheckBox:disabled { color: #a0a4b0; }"
        "QComboBox { background: #27292e; color: #f4f5f7; border: 1px solid #42454e; "
        "border-radius: 8px; padding: 8px 36px 8px 12px; font-size: 14px; min-height: 22px; }"
        "QComboBox:hover { border-color: #626673; }"
        "QComboBox:focus { border: 1px solid #35b8a3; }"
        "QComboBox:disabled { background: #1e1f23; color: #a0a4b0; border-color: #32343b; }"
        "QComboBox::drop-down { width: 28px; border-left: 1px solid #42454e; }"
        "QComboBox::down-arrow { image: none; }"
        "QComboBox QAbstractItemView { background: #27292e; color: #f4f5f7; "
        "selection-background-color: #35b8a3; selection-color: #071714; border: 1px solid #4a4e59; }"
        "QToolTip { background: #26282d; color: #f4f5f7; border: 1px solid #4a4e59; padding: 6px; }"
        "#pageTitle { font-size: 26px; font-weight: 700; color: #f7f8fa; }"
        "#pageSubtitle { font-size: 13px; color: #a7acb8; }"
        "#statusPill { background: #27292e; border: 1px solid #383b44; border-radius: 16px; "
        "padding: 6px 12px; color: #d8dce4; font-weight: 600; }"
        "#flowToggle { color: #f4f5f7; font-weight: 700; }"
        "QPushButton { min-height: 22px; border-radius: 8px; padding: 8px 14px; border: 1px solid #42454e; "
        "background: #27292e; color: #f4f5f7; font-weight: 600; }"
        "QPushButton:hover { background: #31343b; border-color: #5e626e; }"
        "QPushButton:focus { border-color: #35b8a3; }"
        "QPushButton:disabled { color: #a0a4b0; background: #1e1f23; border-color: #32343b; }"
        "#settingsButton, #logButton { min-height: 0px; padding: 6px; border-radius: 8px; "
        "border: 1px solid #32343b; background: #212226; }"
        "#settingsButton:hover, #logButton:hover { background: #2b2d33; border-color: #4c505b; }"
        "#windowMinButton, #windowMaxButton, #windowCloseButton { min-height: 0px; padding: 0px; border-radius: 6px; "
        "border: 1px solid transparent; background: transparent; }"
        "#windowMinButton:hover, #windowMaxButton:hover { background: #2c2e35; border-color: #3e414b; }"
        "#windowCloseButton:hover { background: #c43e48; border-color: #d9535d; }"
        "#ghostButton { border-radius: 8px; padding: 8px 14px; border: 1px solid #42454e; "
        "background: #1f2024; color: #eceef2; font-weight: 600; }"
        "#ghostButton:hover { background: #292b30; }"
        "#ghostButton:focus { border-color: #35b8a3; }"
        "#ghostButton:disabled { background: #1c1d20; color: #a0a4b0; border-color: #303238; }"
        "#accentButton { border-radius: 8px; padding: 8px 18px; border: 1px solid #35b8a3; "
        "background: #35b8a3; color: #071714; font-weight: 700; }"
        "#accentButton:hover { background: #4cc9b5; border-color: #4cc9b5; }"
        "#accentButton:disabled { background: #23252b; border-color: #32343b; color: #6e727e; }"
        "#connectionButton { border-radius: 8px; border: 1px solid #3c3f48; background: #27292e; color: #f4f5f7; "
        "font-size: 13px; font-weight: 600; padding: 6px 14px; min-width: 92px; }"
        "#connectionButton:hover { background: #32353d; border-color: #555966; }"
        "#disconnectButton { border-radius: 8px; border: 1px solid #6b3b42; background: #2e1f22; color: #f2b8be; "
        "font-size: 12px; font-weight: 600; padding: 6px 10px; }"
        "#disconnectButton:hover { border-color: #d97a82; color: #ffe0e2; background: #40262b; }"
        "#disconnectButton:disabled { color: #7d818b; border-color: #32343b; background: #1c1d20; }"
        "#summaryBand, #flowCanvas, #logPanel, #edgeControls { background: #212226; border: 1px solid #32343b; "
        "border-radius: 12px; }"
        "#settingsRow, #serviceRow { background: transparent; border: none; }"
        "#sectionTitle { font-size: 20px; font-weight: 700; color: #f7f8fa; }"
        "#connectionTitle { font-size: 22px; font-weight: 700; color: #f7f8fa; }"
        "#channelPill { color: #7ddbc9; background: #142e2a; border: 1px solid #236b60; "
        "border-radius: 6px; padding: 5px 9px; font-size: 12px; }"
        "#eyebrow { color: #a7acb8; font-size: 10px; font-weight: 700; }"
        "#edgeStatus { color: #ebedf2; font-size: 14px; }"
        "#fieldLabel { color: #cbcfd8; font-size: 14px; font-weight: 600; }"
        "#metricValue { font-size: 17px; font-weight: 700; color: #f7f8fa; }"
        "#metricMeta { font-size: 12px; color: #a7acb8; }"
        "#metricMeta[notice=\"true\"] { color: #f6d465; }"
        "#peerCardMuted, #hostCardAccent { border-radius: 12px; }"
        "#peerCardMuted { background: #222429; color: #f4f5f7; border: 1px solid #3a3d46; }"
        "#peerCardMuted[online=\"false\"] { background: #1b1c20; border: 1px solid #2b2d34; }"
        "#peerCardMuted[online=\"false\"] #hostCardTitle { color: #8e929e; }"
        "#peerCardMuted[online=\"false\"] #hostCardRole { color: #6b6f7a; }"
        "#peerCardMuted[online=\"false\"] #hostCardDetail { color: #747885; }"
        "#peerCardMuted[cursorHere=\"true\"] { background: #26282e; border: 1px solid #6b7180; }"
        "#peerCardMuted[dragging=\"true\"] { background: #1c1e24; border: 2px solid #45c4af; }"
        "#hostCardAccent { background: #27292f; color: #f7f8fa; border: 1px solid #484c57; }"
        "#hostCardAccent[cursorHere=\"true\"] { background: #2b2e35; border: 1px solid #6b7180; }"
        "#peerCardMuted #hostCardTitle { color: #f4f5f7; }"
        "#hostCardAccent #hostCardTitle { color: #ffffff; }"
        "#cardMenuButton { min-height: 0px; padding: 0px; border-radius: 6px; border: 1px solid transparent; "
        "background: transparent; color: #a3a7b3; font-size: 16px; font-weight: 700; }"
        "#cardMenuButton:hover { background: rgba(255, 255, 255, 0.08); border-color: #4a4e59; color: #f4f5f7; }"
        "#cardMenuButton:focus { border-color: #35b8a3; }"
        "#settingsDivider { background: #303238; border: none; max-height: 1px; min-height: 1px; }"
        "#permissionBadgeOk { background: rgba(87, 209, 186, 0.14); border: 1px solid rgba(87, 209, 186, 0.38); "
        "border-radius: 10px; padding: 3px 10px; color: #7ddbc9; font-size: 12px; font-weight: 600; }"
        "#permissionBadgeMuted { background: #27292e; border: 1px solid #42454e; border-radius: 10px; "
        "padding: 3px 10px; color: #c7cbd4; font-size: 12px; font-weight: 600; }"
        "#hostCardRole { color: #9ea2ae; font-size: 10px; font-weight: 700; letter-spacing: 0.6px; }"
        "#hostCardAccent #hostCardRole { color: #cfd3de; }"
        "#hostCardTitle { font-size: 15px; font-weight: 700; }"
        "#hostCardDetail { font-size: 12px; font-weight: 500; color: #aab0bc; min-height: 0px; }"
        "#hostCardAccent #hostCardDetail { color: #b8bdc9; }"
        "#hostCardState { border: 1px solid rgba(161, 165, 176, 0.22); border-radius: 11px; "
        "background: rgba(161, 165, 176, 0.12); color: #a3a7b3; padding: 3px 11px; "
        "font-size: 11px; font-weight: 600; }"
        "#connectionLine { background: #35b8a3; border: none; }"
        "#logView { background: #141517; border: 1px solid #2a2c32; border-radius: 8px; color: #d8dce4; "
        "padding: 10px; font-family: 'SF Mono', 'Monospace'; font-size: 12px; }"
        "QMenu { background: #27292e; color: #f4f5f7; border: 1px solid #42454e; padding: 6px; }"
        "QMenu::item { padding: 8px 20px; }"
        "QMenu::item:selected { background: #16443d; color: #ffffff; }");
}

QString statusBadgeStyle(BadgeTone tone) {
    switch (tone) {
        case BadgeTone::Active:
            return QStringLiteral(
                "background: rgba(87, 209, 186, 0.14); color: #7ddbc9; "
                "border: 1px solid rgba(87, 209, 186, 0.38); border-radius: 11px; "
                "padding: 3px 11px; font-size: 11px; font-weight: 600;");
        case BadgeTone::Warning:
            return QStringLiteral(
                "background: rgba(245, 194, 17, 0.14); color: #f6d465; "
                "border: 1px solid rgba(245, 194, 17, 0.34); border-radius: 11px; "
                "padding: 3px 11px; font-size: 11px; font-weight: 600;");
        case BadgeTone::Muted:
            return QStringLiteral(
                "background: rgba(161, 165, 176, 0.12); color: #a3a7b3; "
                "border: 1px solid rgba(161, 165, 176, 0.22); border-radius: 11px; "
                "padding: 3px 11px; font-size: 11px; font-weight: 600;");
    }
    return {};
}

BadgeTone peerStateBadgeTone(bool daemonAvailable, bool enabled, bool connected, bool paired, bool ready) {
    if (!daemonAvailable || !enabled)
        return BadgeTone::Muted;
    if (connected)
        return paired && ready ? BadgeTone::Active : BadgeTone::Warning;
    return BadgeTone::Muted;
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
        return QCoreApplication::translate("MainWindow", "● Unknown");
    if (!enabled)
        return QCoreApplication::translate("MainWindow", "● Disabled");
    if (connected) {
        if (!paired)
            return QCoreApplication::translate("MainWindow", "● Pairing");
        return ready ? QCoreApplication::translate("MainWindow", "● Connected")
                     : QCoreApplication::translate("MainWindow", "● Connecting");
    }
    if (paired || hasIdentity)
        return QCoreApplication::translate("MainWindow", "● Offline");
    return QCoreApplication::translate("MainWindow", "● Not paired");
}

void DarkComboBox::paintEvent(QPaintEvent* event) {
    QComboBox::paintEvent(event);

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(
        QPen(isEnabled() ? QColor("#d5d9e2") : QColor("#9a9fa8"), 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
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
        if (QWidget* hit = childAt(event->position().toPoint())) {
            if (hit->inherits("QAbstractButton")) {
                QFrame::mousePressEvent(event);
                return;
            }
        }
        _press_pos = event->position().toPoint();
        _pressed = true;
        _dragging = false;
        setCursor(Qt::ClosedHandCursor);
        if (_press_callback)
            _press_callback(event->globalPosition().toPoint());
        event->accept();
        return;
    }
    QFrame::mousePressEvent(event);
}

void DraggableHostCard::mouseMoveEvent(QMouseEvent* event) {
    if (_pressed && (event->buttons() & Qt::LeftButton) != 0) {
        if ((event->position().toPoint() - _press_pos).manhattanLength() >= QApplication::startDragDistance())
            _dragging = true;
        if (_dragging && _preview_callback)
            _preview_callback(event->globalPosition().toPoint());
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
        _drop_callback(event->globalPosition().toPoint());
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
    constexpr int trackWidth{46};
    constexpr int trackHeight{24};
    constexpr int labelGap{10};
    if (text().isEmpty())
        return {trackWidth + 2, trackHeight + 4};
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

    constexpr int trackWidth{46};
    constexpr int trackHeight{24};
    constexpr int thumbSize{20};
    constexpr int labelGap{10};
    constexpr int margin{2};

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const int trackX = text().isEmpty() ? 1 : 0;
    const QRect trackRect(trackX, (height() - trackHeight) / 2, trackWidth, trackHeight);
    const QColor trackColor = !isEnabled() ? QColor("#2c2e35") : isChecked() ? QColor("#1e6e63") : QColor("#2a2c32");
    const QColor trackBorder = isChecked() && isEnabled() ? QColor("#3eb8a5") : QColor("#4b4e59");
    const QColor thumbColor = isChecked() && isEnabled() ? QColor("#ffffff") : QColor("#a9adb8");
    const QRect thumbRect(isChecked() ? trackRect.right() - thumbSize - margin + 1 : trackRect.left() + margin,
                          trackRect.top() + margin, thumbSize, thumbSize);

    painter.setPen(QPen(trackBorder, 1));
    painter.setBrush(trackColor);
    painter.drawRoundedRect(trackRect, trackHeight / 2.0, trackHeight / 2.0);

    painter.setPen(Qt::NoPen);
    painter.setBrush(thumbColor);
    painter.drawEllipse(thumbRect);

    if (!text().isEmpty()) {
        const QRect textRect(trackRect.right() + 1 + labelGap, 0, width() - trackRect.width() - labelGap, height());
        painter.setPen(isEnabled() ? QColor("#f4f5f7") : QColor("#a0a4b0"));
        painter.setFont(font());
        painter.drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft, text());
    }
    if (hasFocus()) {
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(QColor("#35b8a3"), 1, Qt::DashLine));
        painter.drawRoundedRect(rect().adjusted(0, 0, -1, -1), 4, 4);
    }
}

WindowHeaderBar::WindowHeaderBar(QWidget* parent, bool allowMaximize) : QFrame(parent), _allow_maximize(allowMaximize) {
    setObjectName("windowHeaderBar");
    setFixedHeight(36);
}

void WindowHeaderBar::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) {
        if (QWidget* hit = childAt(event->position().toPoint())) {
            if (hit->inherits("QAbstractButton")) {
                QFrame::mousePressEvent(event);
                return;
            }
        }
        if (auto* top = window()) {
            if (auto* handle = top->windowHandle()) {
                handle->startSystemMove();
                event->accept();
                return;
            }
        }
    }
    QFrame::mousePressEvent(event);
}

void WindowHeaderBar::mouseDoubleClickEvent(QMouseEvent* event) {
    if (!_allow_maximize) {
        QFrame::mouseDoubleClickEvent(event);
        return;
    }
    if (event->button() == Qt::LeftButton) {
        if (QWidget* hit = childAt(event->position().toPoint())) {
            if (hit->inherits("QAbstractButton")) {
                QFrame::mouseDoubleClickEvent(event);
                return;
            }
        }
        if (auto* top = window()) {
            if (top->isMaximized())
                top->showNormal();
            else
                top->showMaximized();
            event->accept();
            return;
        }
    }
    QFrame::mouseDoubleClickEvent(event);
}

FramelessResizeFilter::FramelessResizeFilter(QWidget* target) : QObject(target), _target(target) {
    if (qApp)
        qApp->installEventFilter(this);
}

Qt::Edges FramelessResizeFilter::edgesForPosition(const QPoint& pos) const {
    if (!_target || !_target->rect().contains(pos))
        return {};
    constexpr int margin{6};
    Qt::Edges edges;
    if (pos.x() < margin)
        edges |= Qt::LeftEdge;
    else if (pos.x() >= _target->width() - margin)
        edges |= Qt::RightEdge;
    if (pos.y() < margin)
        edges |= Qt::TopEdge;
    else if (pos.y() >= _target->height() - margin)
        edges |= Qt::BottomEdge;
    return edges;
}

bool FramelessResizeFilter::eventFilter(QObject* watched, QEvent* event) {
    if (!_target || !watched || !watched->isWidgetType())
        return false;
    auto* widget = dynamic_cast<QWidget*>(watched);
    if (!widget || widget->window() != _target || _target->isMaximized() || _target->isFullScreen()) {
        if (_resize_cursor_active) {
            _target->unsetCursor();
            _resize_cursor_active = false;
        }
        return false;
    }
    if (event->type() == QEvent::MouseMove || event->type() == QEvent::HoverMove) {
        QPoint globalPos;
        if (event->type() == QEvent::MouseMove) {
            auto* mouse = dynamic_cast<QMouseEvent*>(event);
            if (!mouse || mouse->buttons() != Qt::NoButton)
                return false;
            globalPos = mouse->globalPosition().toPoint();
        } else {
            auto* hover = dynamic_cast<QHoverEvent*>(event);
            if (!hover)
                return false;
            globalPos = widget->mapToGlobal(hover->position().toPoint());
        }
        const auto edges = edgesForPosition(_target->mapFromGlobal(globalPos));
        if (edges == Qt::Edges()) {
            if (_resize_cursor_active) {
                _target->unsetCursor();
                _resize_cursor_active = false;
            }
            return false;
        }
        Qt::CursorShape shape = Qt::ArrowCursor;
        if (edges == (Qt::LeftEdge | Qt::TopEdge) || edges == (Qt::RightEdge | Qt::BottomEdge))
            shape = Qt::SizeFDiagCursor;
        else if (edges == (Qt::RightEdge | Qt::TopEdge) || edges == (Qt::LeftEdge | Qt::BottomEdge))
            shape = Qt::SizeBDiagCursor;
        else if (edges.testFlag(Qt::LeftEdge) || edges.testFlag(Qt::RightEdge))
            shape = Qt::SizeHorCursor;
        else
            shape = Qt::SizeVerCursor;
        _target->setCursor(shape);
        _resize_cursor_active = true;
        return false;
    }
    if (event->type() == QEvent::MouseButtonPress) {
        auto* mouse = dynamic_cast<QMouseEvent*>(event);
        if (!mouse || mouse->button() != Qt::LeftButton)
            return false;
        const auto edges = edgesForPosition(_target->mapFromGlobal(mouse->globalPosition().toPoint()));
        if (edges == Qt::Edges())
            return false;
        if (auto* handle = _target->windowHandle()) {
            if (handle->startSystemResize(edges))
                return true;
        }
    }
    return false;
}

}
