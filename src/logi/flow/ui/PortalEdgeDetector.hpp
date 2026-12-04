#pragma once

#include <QObject>
#include <QPointF>
#include <QProcess>
#include <QRect>
#include <QTimer>
#include <QVector>

#include <optional>

namespace logi::flow::ui {

// Portal pixel boundaries differ from QRect's inclusive right/bottom pixels.
struct PortalBarrier {
    int x1 = 0, y1 = 0, x2 = 0, y2 = 0;
};
std::optional<PortalBarrier> portalBarrier(const QRect& zone, int side);
std::optional<double> portalEdgePosition(const QRect& zone, int side, const QPointF& position);

// A consented compositor edge (manual one-shot or paused continuous session).
// The helper owns D-Bus/EIS; these
// private QProcess pipes are not a daemon/control API. No Flow code runs there.
class PortalEdgeDetector final : public QObject {
    Q_OBJECT
public:
    explicit PortalEdgeDetector(QObject* parent = nullptr);
    ~PortalEdgeDetector() override;
    void start(int side, bool continuous = false, bool guardReturn = false, bool rememberPermission = false,
               bool prepareOnly = false);
    void resume(bool guardReturn = false);
    void suspend();  // Disable capture, retaining the consented continuous session.
    // Reconfigure at most two distinct sides in the SAME consented session.
    // Disable is acknowledged before replacing barriers; no permission retry.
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

// Main.cpp calls this BEFORE constructing QApplication/MainWindow. It needs
// only QCoreApplication and cannot talk to the Flow daemon.
int runPortalEdgeHelper(int side, bool continuous = false, bool guardReturn = false, bool rememberPermission = false,
                        bool prepareOnly = false);

}  // namespace logi::flow::ui
