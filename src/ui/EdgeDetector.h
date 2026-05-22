#ifndef LOGI_EDGE_DETECTOR_H
#define LOGI_EDGE_DETECTOR_H

#include <QObject>
#include <QThread>
#include <QMutex>
#include <atomic>

namespace logi {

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
    enum Direction {
        Reverse = 0, // left/top edge — cursor leaves "leftward"
        Forward  = 1  // right/bottom edge — cursor leaves "rightward"
    };
    Q_ENUM(Direction)

    explicit EdgeDetector(QObject *parent = nullptr);
    ~EdgeDetector();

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
    /// @param direction 0=reverse(left/top), 1=forward(right/bottom)
    /// @param pos Normalized position along the edge (0.0–1.0)
    void edgeTriggered(int direction, double pos);

    void errorOccurred(const QString &message);

private slots:
    void onReadLoopFinished();

private:
    void readLoop();
    QStringList findMouseDevices() const;
    int openDevices(const QStringList &devices);
    void closeDevices();
    void processEvent(int fd);

    // Screen geometry (atomic-ish via mutex)
    QMutex m_geometryMutex;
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

    // Thread
    QThread *m_thread = nullptr;
};

} // namespace logi

#endif // LOGI_EDGE_DETECTOR_H