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
        Reverse = 0,
        Forward = 1
    };
    Q_ENUM(Direction)

    explicit EdgeDetector(QObject* parent = nullptr);
    ~EdgeDetector() override;

    struct MouseCandidate {
        QString path;
        QString name;
        QString uniq;
        QString hidrawPath;
    };

    bool start();

    void stop();

    void setPreferredDevice(const QString& path);

    QVector<MouseCandidate> deviceCandidates() const;
    void refreshDeviceCandidates();

    void updateScreenGeometry();

    void setEdgeThreshold(int pixels);

    void setCooldownMs(int ms);

    bool isRunning() const;
    static bool supportsSystemCursorPosition();
    void setCursorPosition(double x, double y, bool disarmIfAtEdge = true);

signals:

    void edgeTriggered(int side, int direction, double pos);

    void errorOccurred(const QString& message);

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

    void emitStatus(const QString& message);

    QMutex _geometry_mutex;
    QRect _virtual_geometry;
    QVector<QRect> _screen_geometries;
    int _screen_width = 0;
    int _screen_height = 0;

    int _edge_threshold = 5;
    int _cooldown_ms = 500;
    std::atomic<bool> _running{false};
    std::atomic<bool> _cursor_sync_pending{false};
    std::atomic<std::uint64_t> _generation{0};

    QMutex _cursor_mutex;
    double _cursor_x = 0;
    double _cursor_y = 0;
    bool _cursor_initialized = false;
    bool _disarm_until_leave_edge = false;
    std::optional<std::chrono::steady_clock::time_point> _last_trigger;

    std::vector<core::UniqueFd> _fds;
    core::UniqueFd _wake_fd;

    QString _selected_device_name;

    QString _preferred_device_path;

    mutable QVector<MouseCandidate> _candidates;

    int _abs_min_x = 0;
    int _abs_max_x = 0;
    int _abs_min_y = 0;
    int _abs_max_y = 0;

    QThread* _thread = nullptr;
};

}
