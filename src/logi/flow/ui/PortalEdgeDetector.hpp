#pragma once

#include <QObject>
#include <QPointF>
#include <QProcess>
#include <QRect>
#include <QTimer>
#include <QVector>

#include <optional>

namespace logi::flow::ui {

struct PortalBarrier {
    int x1 = 0, y1 = 0, x2 = 0, y2 = 0;
};
struct ZoneBarrier {
    QRect zone;
    PortalBarrier barrier;
};
std::optional<PortalBarrier> portalBarrier(const QRect& zone, int side);
[[nodiscard]] bool validPortalZones(const QVector<QRect>& zones);
[[nodiscard]] QVector<ZoneBarrier> portalBarriers(const QVector<QRect>& zones, int side);
std::optional<double> portalEdgePosition(const QRect& zone, int side, const QPointF& position);

class PortalEdgeDetector final : public QObject {
    Q_OBJECT
public:
    explicit PortalEdgeDetector(QObject* parent = nullptr);
    ~PortalEdgeDetector() override;
    void start(int side, bool continuous = false, bool guardReturn = false, bool rememberPermission = false,
               bool prepareOnly = false);
    void resume(bool guardReturn = false);
    void suspend();

    void configureSides(QVector<int> sides, quint64 layoutGeneration);
    void cancel(const QString& reason = QStringLiteral("Portal edge cancelled"));
    bool isActive() const { return _process != nullptr; }
    bool hasArmed() const { return _has_armed; }
    bool isSuspended() const { return isActive() && _suspended; }
    bool approvalPending() const { return isActive() && _continuous && !_prepared; }
    static bool compiledIn();

signals:
    void edgeTriggered(int side, int direction, double position);
    void statusMessage(const QString& message);
    void activeChanged(bool active);
    void guardReleased();

private:
    friend struct PortalEdgeDetectorTestAccess;
    void consume(QProcess* process);
    QProcess* detachHelper();
    void fail(const QString& message);
    void sendConfiguration();
    QString _program;
    QProcess* _process = nullptr;
    QTimer _watchdog;
    QTimer _lifetime;
    QTimer _suspend_limit;
    QByteArray _buffer;
    std::optional<double> _candidate;
    int _side = -1;
    bool _armed = false;
    bool _continuous = false;
    bool _resume_pending = false;
    bool _guard_pending = false;
    bool _prepared = true;
    bool _has_armed = false;
    bool _suspended = false;
    bool _suspend_pending = false;
    quint64 _generation = 0;
    QVector<int> _sides;
    quint64 _layout_generation = 0;
    quint64 _configuration = 0;
    quint64 _sent_configuration = 0;
    bool _multi_sides = false;
    bool _configuration_pending = false;
    bool _configuration_sent = false;
};

int runPortalEdgeHelper(int side, bool continuous = false, bool guardReturn = false, bool rememberPermission = false,
                        bool prepareOnly = false);

}
