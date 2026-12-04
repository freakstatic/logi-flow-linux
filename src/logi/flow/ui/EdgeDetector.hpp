#pragma once

#include "core/UniqueFd.hpp"

#include <QMutex>
#include <QObject>
#include <QRect>
#include <QThread>
#include <QVector>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <optional>
#include <vector>

namespace logi::flow::ui {

///
/// Monitors mouse movement via /dev/input/eventX devices.
/// Kernel motion requests a GUI-thread cursor confirmation. Raw relative or
/// touchpad counts never authorize an edge. Global confirmation is available
/// only on native X11; Wayland/XWayland must use the consented portal backend.
///
class EdgeDetector : public QObject {
    Q_OBJECT

public:
    enum Side {
        Left = 0,
        Right = 1,
        Top = 2,
        Bottom = 3
    };
    Q_ENUM(Side)

    enum Direction {
        Reverse = 0,  // left/top edge — cursor leaves "leftward"
        Forward = 1   // right/bottom edge — cursor leaves "rightward"
    };
    Q_ENUM(Direction)

    explicit EdgeDetector(QObject* parent = nullptr);
    ~EdgeDetector() override;

    /// One detected /dev/input/eventX device that looks like a mouse.
    /// `path` is the device node (e.g. "/dev/input/event9"), `name` is the
    /// EVIOCGNAME result (e.g. "Logitech MX Master 3").  `uniq` is the
    /// HID uniq string from sysfs (e.g. "4c-47-74-93") used to correlate
    /// with /dev/hidrawN devices.  `hidrawPath` is the corresponding
    /// /dev/hidrawN device node if one was found via sysfs, or empty.
    struct MouseCandidate {
        QString path;
        QString name;
        QString uniq;
        QString hidrawPath;
    };

    /// Start monitoring. Call after setting screen geometry via updateScreenGeometry().
    bool start();

    /// Stop monitoring.
    void stop();

    /// Pin the EdgeDetector to a specific /dev/input/eventX path.  When
    /// `path` is non-empty, start() skips the auto-probe and uses that
    /// device directly.  Empty string restores the default behavior
    /// (open every candidate, probe for the active one).  Must be called
    /// before start(); changes after start() take effect on the next
    /// start().
    void setPreferredDevice(const QString& path);

    /// Cached list of mouse candidates from the last start() (or empty
    /// if start() hasn't been called yet).  The UI uses this to populate
    /// a device-picker dropdown.
    QVector<MouseCandidate> deviceCandidates() const;
    void refreshDeviceCandidates();

    /// Update screen geometry from Qt. Call on startup and when screens change.
    void updateScreenGeometry();

    /// Set the edge threshold in pixels (default: 5).
    void setEdgeThreshold(int pixels);

    /// Set the cooldown between triggers in ms (default: 500).
    void setCooldownMs(int ms);

    bool isRunning() const;
    static bool supportsSystemCursorPosition();
    void setCursorPosition(double x, double y, bool disarmIfAtEdge = true);

signals:
    /// Emitted when cursor reaches a screen edge.
    /// @param side 0=left, 1=right, 2=top, 3=bottom
    /// @param direction 0=reverse(left/top), 1=forward(right/bottom)
    /// @param pos Normalized position along the edge (0.0–1.0)
    void edgeTriggered(int side, int direction, double pos);

    void errorOccurred(const QString& message);

    /// Emitted during start() with a human-readable line describing which
    /// /dev/input/eventX device was selected (or skipped).  Wired up to the
    /// main window's in-app log so users can see device-selection decisions
    /// without attaching a debugger.
    void statusMessage(const QString& message);

private:
    friend struct EdgeDetectorTestAccess;
    void readLoop();
    void probeActiveDevice();
    QStringList findMouseDevices() const;
    int openDevices(const QStringList& devices);
    void closeDevices();
    void processEvent(int fd);
    bool syncCursorPositionFromSystem(bool disarmIfAtEdge = false);
    void checkConfirmedCursor(const QPoint& globalPosition);

    // Helper: emits a statusMessage() with the standard "[EdgeDetector]"
    // prefix so the in-app log lines up with the existing qDebug() output.
    void emitStatus(const QString& message);

    // Screen geometry (atomic-ish via mutex)
    QMutex _geometry_mutex;
    QRect _virtual_geometry;
    QVector<QRect> _screen_geometries;
    int _screen_width = 0;
    int _screen_height = 0;

    // Edge detection state
    int _edge_threshold = 5;
    int _cooldown_ms = 500;
    std::atomic<bool> _running{false};
    std::atomic<bool> _cursor_sync_pending{false};
    std::atomic<std::uint64_t> _generation{0};

    // Cursor tracking
    QMutex _cursor_mutex;
    double _cursor_x = 0;
    double _cursor_y = 0;
    bool _cursor_initialized = false;
    bool _disarm_until_leave_edge = false;
    std::optional<std::chrono::steady_clock::time_point> _last_trigger;

    // File descriptors
    std::vector<core::UniqueFd> _fds;
    core::UniqueFd _wake_fd;

    // EVIOCGNAME result for the selected mouse device, captured in
    // openDevices() so start() can surface it through statusMessage().
    QString _selected_device_name;

    // User override: when non-empty, start() uses this path instead of
    // probing.  Set via setPreferredDevice() before start().
    QString _preferred_device_path;

    // Cached mouse candidates from the last findMouseDevices() pass.
    // Surfaced via deviceCandidates() so the UI can build a picker.
    mutable QVector<MouseCandidate> _candidates;

    // Absolute-axis range for touchpad scaling (queried via EVIOCGABS).
    // When non-zero, ABS_X/ABS_Y values are scaled from [absMin, absMax]
    // to [0, screenWidth-1] / [0, screenHeight-1].
    int _abs_min_x = 0;
    int _abs_max_x = 0;
    int _abs_min_y = 0;
    int _abs_max_y = 0;

    // Thread
    QThread* _thread = nullptr;
};

}  // namespace logi::flow::ui
