// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QCheckBox>
#include <QComboBox>
#include <QFrame>
#include <QIcon>
#include <QPoint>
#include <QString>

#include <functional>

namespace logi::flow::ui {

void applyDarkWindowPalette();
void applyStyleSheetIfChanged(QWidget* widget, const QString& styleSheet);

[[nodiscard]] QIcon settingsIcon();
[[nodiscard]] QString mainWindowStyleSheet();
[[nodiscard]] QString peerBadgeStyle(bool active);
[[nodiscard]] QString edgeSideDisplayName(int side);
[[nodiscard]] QString formatPeerStateBadge(bool daemonAvailable, bool enabled, bool connected, bool paired, bool ready,
                                           bool hasIdentity = true);

class DarkComboBox : public QComboBox {
public:
    using QComboBox::QComboBox;

protected:
    void paintEvent(QPaintEvent* event) override;
};

class DraggableHostCard : public QFrame {
public:
    using PressCallback = std::function<void(const QPoint&)>;
    using PreviewCallback = std::function<void(const QPoint&)>;
    using DropCallback = std::function<void(const QPoint&)>;
    using EndCallback = std::function<void()>;

    explicit DraggableHostCard(QWidget* parent = nullptr);

    void setPressCallback(PressCallback callback);
    void setPreviewCallback(PreviewCallback callback);
    void setDropCallback(DropCallback callback);
    void setEndCallback(EndCallback callback);

protected:
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    bool event(QEvent* event) override;

private:
    QPoint _press_pos;
    bool _pressed = false;
    bool _dragging = false;
    PressCallback _press_callback;
    PreviewCallback _preview_callback;
    DropCallback _drop_callback;
    EndCallback _end_callback;
};

class ToggleSwitch : public QCheckBox {
public:
    explicit ToggleSwitch(const QString& text, QWidget* parent = nullptr);

    [[nodiscard]] QSize sizeHint() const override;
    [[nodiscard]] QSize minimumSizeHint() const override;

protected:
    bool hitButton(const QPoint& position) const override;
    void paintEvent(QPaintEvent* event) override;
};

}  // namespace logi::flow::ui
