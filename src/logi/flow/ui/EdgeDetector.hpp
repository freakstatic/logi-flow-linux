#pragma once

#include <QMutex>
#include <QObject>
#include <QRect>
#include <QThread>
#include <QVector>

#include <atomic>

namespace logi::flow::ui {

///
/// Monitors mouse movement via /dev/input/eventX devices.
/// Tracks absolute cursor position from relative deltas,
/// and emits edgeTriggered() when the cursor hits a screen edge.
///
/// Works on both X11 and Wayland since it reads kernel input events directly.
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

    /// Start monitoring. Call after setting screen geometry via updateScreenGeometry().
    bool start();

    /// Stop monitoring.
    void stop();

    /// Update screen geometry from Qt. Call on startup and when screens change.
    void updateScreenGeometry();

    /// Set the edge threshold in pixels (default: 5).
    void setEdgeThreshold(int pixels);

    /// Set the cooldown between triggers in ms (default: 500).
    void setCooldownMs(int ms);

    bool isRunning() const;
    void setCursorPosition(double x, double y, bool disarmIfAtEdge = true);

signals:
    /// Emitted when cursor reaches a screen edge.
    /// @param side 0=left, 1=right, 2=top, 3=bottom
    /// @param direction 0=reverse(left/top), 1=forward(right/bottom)
    /// @param pos Normalized position along the edge (0.0–1.0)
    void edgeTriggered(int side, int direction, double pos);

    void errorOccurred(const QString& message);

private slots:
    void onReadLoopFinished();

private:
    void readLoop();
    QStringList findMouseDevices() const;
    int openDevices(const QStringList& devices);
    void closeDevices();
    void processEvent(int fd);
    bool syncCursorPositionFromSystem(bool disarmIfAtEdge = false);

    // Screen geometry (atomic-ish via mutex)
    QMutex m_geometryMutex;
    QRect m_virtualGeometry;
    QVector<QRect> m_screenGeometries;
    int m_screenWidth = 0;
    int m_screenHeight = 0;

    // Edge detection state
    int m_edgeThreshold = 5;
    int m_cooldownMs = 500;
    std::atomic<bool> m_running{false};

    // Cursor tracking
    QMutex m_cursorMutex;
    double m_cursorX = 0;
    double m_cursorY = 0;
    bool m_cursorInitialized = false;
    bool m_disarmUntilLeaveEdge = false;

    // File descriptors
    QList<int> m_fds;

    // Absolute-axis range for touchpad scaling (queried via EVIOCGABS).
    // When non-zero, ABS_X/ABS_Y values are scaled from [absMin, absMax]
    // to [0, screenWidth-1] / [0, screenHeight-1].
    int m_absMinX = 0;
    int m_absMaxX = 0;
    int m_absMinY = 0;
    int m_absMaxY = 0;

    // Thread
    QThread* m_thread = nullptr;
};

}  // namespace logi::flow::ui
