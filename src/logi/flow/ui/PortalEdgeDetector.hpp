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
    void suspend(); // Disable capture, retaining the consented continuous session.
    // Reconfigure at most two distinct sides in the SAME consented session.
    // Disable is acknowledged before replacing barriers; no permission retry.
    void configureSides(QVector<int> sides, quint64 layoutGeneration);
    void cancel(const QString& reason = QStringLiteral("Portal edge cancelled"));
    bool isActive() const { return m_process != nullptr; }
    bool hasArmed() const { return m_hasArmed; }
    bool isSuspended() const { return isActive() && m_suspended; }
    bool approvalPending() const { return isActive() && m_continuous && !m_prepared; }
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
    QString m_program;
    QProcess* m_process = nullptr;
    QTimer m_watchdog;
    QTimer m_lifetime;
    QTimer m_suspendLimit;
    QByteArray m_buffer;
    std::optional<double> m_candidate;
    int m_side = -1;
    bool m_armed = false;
    bool m_continuous = false;
    bool m_resumePending = false;
    bool m_guardPending = false;
    bool m_prepared = true;
    bool m_hasArmed = false;
    bool m_suspended = false;
    bool m_suspendPending = false;
    quint64 m_generation = 0;
    QVector<int> m_sides;
    quint64 m_layoutGeneration = 0;
    quint64 m_configuration = 0;
    quint64 m_sentConfiguration = 0;
    bool m_multiSides = false;
    bool m_configurationPending = false;
    bool m_configurationSent = false;
};

// Main.cpp calls this BEFORE constructing QApplication/MainWindow. It needs
// only QCoreApplication and cannot talk to the Flow daemon.
int runPortalEdgeHelper(int side, bool continuous = false, bool guardReturn = false,
                       bool rememberPermission = false, bool prepareOnly = false);

}  // namespace logi::flow::ui
