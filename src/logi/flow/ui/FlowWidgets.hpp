#pragma once

#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QFrame>
#include <QIcon>
#include <QPixmap>
#include <QPoint>
#include <QString>
#include <QVariant>

#include <functional>

namespace logi::flow::ui {

enum class BadgeTone {
    Active,
    Warning,
    Muted
};

void applyDarkWindowPalette();
void applyStyleSheetIfChanged(QWidget* widget, const QString& styleSheet);
void setDynamicPropertyIfChanged(QWidget* widget, const char* name, const QVariant& value);

[[nodiscard]] QIcon settingsIcon();
[[nodiscard]] QIcon activityLogIcon();
[[nodiscard]] QIcon windowMinimizeIcon();
[[nodiscard]] QIcon windowMaximizeIcon(bool maximized);
[[nodiscard]] QIcon windowCloseIcon();
[[nodiscard]] QPixmap monitorGlyphPixmap(const QColor& color);
[[nodiscard]] QString mainWindowStyleSheet();
[[nodiscard]] QString statusBadgeStyle(BadgeTone tone);
[[nodiscard]] QString edgeSideDisplayName(int side);
[[nodiscard]] BadgeTone peerStateBadgeTone(bool daemonAvailable, bool enabled, bool connected, bool paired, bool ready);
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
    bool _pressed{false};
    bool _dragging{false};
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

class WindowHeaderBar : public QFrame {
public:
    explicit WindowHeaderBar(QWidget* parent = nullptr, bool allowMaximize = true);

protected:
    void mousePressEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;

private:
    bool _allow_maximize{true};
};

class FramelessResizeFilter : public QObject {
public:
    explicit FramelessResizeFilter(QWidget* target);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    [[nodiscard]] Qt::Edges edgesForPosition(const QPoint& pos) const;

    QWidget* _target{nullptr};
    bool _resize_cursor_active{false};
};

}
