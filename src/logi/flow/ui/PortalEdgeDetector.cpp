#include "logi/flow/ui/PortalEdgeDetector.hpp"

#include <QCoreApplication>
#include <QDebug>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace logi::flow::ui {

std::optional<PortalBarrier> portalBarrier(const QRect& zone, int side) {
    if (zone.width() < 2 || zone.height() < 2 || side < 0 || side > 3)
        return std::nullopt;
    const auto right = qint64(zone.x()) + zone.width();
    const auto bottom = qint64(zone.y()) + zone.height();
    if (right > std::numeric_limits<int>::max() || bottom > std::numeric_limits<int>::max())
        return std::nullopt;
    switch (side) {
        case 0: return PortalBarrier{zone.x(), zone.y(), zone.x(), int(bottom - 1)};
        case 1: return PortalBarrier{int(right), zone.y(), int(right), int(bottom - 1)};
        case 2: return PortalBarrier{zone.x(), zone.y(), int(right - 1), zone.y()};
        case 3: return PortalBarrier{zone.x(), int(bottom), int(right - 1), int(bottom)};
    }
    return std::nullopt;
}

std::optional<double> portalEdgePosition(const QRect& zone, int side, const QPointF& position) {
    if (!portalBarrier(zone, side) || !std::isfinite(position.x()) || !std::isfinite(position.y()))
        return std::nullopt;
    // The compositor may report a point beyond a barrier after fast motion.
    const double value = side < 2 ? (position.y() - zone.y()) / (zone.height() - 1.0)
                                  : (position.x() - zone.x()) / (zone.width() - 1.0);
    return std::clamp(value, 0.0, 1.0);
}

PortalEdgeDetector::PortalEdgeDetector(QObject* parent)
    : QObject(parent), m_program(QCoreApplication::applicationFilePath()) {
    m_watchdog.setSingleShot(true);
    m_watchdog.setInterval(2000);
    m_lifetime.setSingleShot(true);
    m_lifetime.setInterval(150000);
    m_suspendLimit.setSingleShot(true);
    m_suspendLimit.setInterval(1000);
    connect(&m_watchdog, &QTimer::timeout, this, [this] { fail(tr("Portal helper stopped responding; disarmed")); });
    connect(&m_lifetime, &QTimer::timeout, this, [this] { fail(tr("Portal trial time limit; disarmed")); });
    connect(&m_suspendLimit, &QTimer::timeout, this, [this] {
        fail(tr("Portal capture did not suspend in time; disarmed"));
    });
    connect(this, &PortalEdgeDetector::statusMessage, this, [](const QString& message) {
        qInfo().noquote() << "Portal edge:" << message;
    });
}

PortalEdgeDetector::~PortalEdgeDetector() {
    for (auto* process : findChildren<QProcess*>()) {
        process->disconnect(this);
        process->kill(); // Closing its dedicated bus also releases capture.
        process->waitForFinished(1000);
    }
}

bool PortalEdgeDetector::compiledIn() {
#ifdef LOGI_FLOW_HAVE_PORTAL
    return true;
#else
    return false;
#endif
}

void PortalEdgeDetector::start(int side, bool continuous, bool guardReturn, bool rememberPermission, bool prepareOnly) {
    if (isActive())
        return;
    for (auto* process : findChildren<QProcess*>()) {
        if (process->state() != QProcess::NotRunning) {
            emit statusMessage(continuous ? tr("Previous portal session is closing; waiting to retry")
                                          : tr("Previous portal session is closing; wait, then Arm again"));
            return;
        }
    }
    if (!compiledIn() || side < 0 || side > 3) {
        emit statusMessage(tr("Portal backend unavailable in this build; edges remain off"));
        return;
    }
    m_buffer.clear();
    m_candidate.reset();
    m_armed = false;
    m_continuous = continuous;
    m_prepared = !(continuous && prepareOnly);
    m_hasArmed = false;
    m_suspended = m_suspendPending = false;
    m_suspendLimit.stop();
    m_resumePending = continuous && !prepareOnly;
    m_guardPending = continuous && guardReturn;
    m_side = side;
    if (m_multiSides) {
        m_configurationPending = true;
        m_configurationSent = false;
    }
    const auto generation = ++m_generation;
    auto* process = new QProcess(this);
    m_process = process;
    connect(process, &QProcess::readyReadStandardOutput, this, [this, process] {
        if (m_process == process)
            consume(process);
    });
    connect(process, &QProcess::readyReadStandardError, this, [process] {
        // Drain library diagnostics without exposing input data or allowing an
        // unbounded QProcess stderr buffer. Status uses the validated stdout API.
        process->readAllStandardError();
    });
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError error) {
        if (m_process == process && error == QProcess::FailedToStart)
            fail(tr("Could not start portal helper"));
    });
    connect(process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
        [this, process, generation](int code, QProcess::ExitStatus status) {
            if (m_process != process) {
                process->deleteLater();
                return;
            }
            consume(process);
            if (m_process != process)
                return;
            if (!m_buffer.isEmpty()) {
                fail(tr("Incomplete portal helper response; disarmed"));
                return;
            }
            const auto candidate = m_candidate;
            const int side = m_side;
            detachHelper();
            process->deleteLater();
            emit activeChanged(false);
            if (code == 0 && status == QProcess::NormalExit && candidate && generation == m_generation) {
                emit statusMessage(tr("Portal edge confirmed and released; rearm manually"));
                qInfo() << "Portal edge confirmed: side=" << side << "position=" << *candidate;
                emit edgeTriggered(side, side == 0 || side == 2 ? 0 : 1, *candidate);
            } else {
                emit statusMessage(m_continuous ? tr("Portal session ended; automatic edges paused")
                                               : tr("Portal disarmed; press Arm to request a new session"));
            }
        });
    emit activeChanged(true);
    emit statusMessage(continuous ? tr("Requesting pointer permission for automatic edges")
                                  : tr("Requesting pointer permission (one-shot, 40-second arm limit)"));
    m_watchdog.start();
    m_lifetime.start();
    QStringList arguments{continuous ? QStringLiteral("--portal-edge-helper-continuous")
                                     : QStringLiteral("--portal-edge-helper"), QString::number(side)};
    if (continuous && guardReturn) arguments.append(QStringLiteral("guard"));
    if (continuous && rememberPermission) arguments.append(QStringLiteral("remember"));
    if (continuous && prepareOnly) arguments.append(QStringLiteral("prepare"));
    process->start(m_program, arguments);
}

void PortalEdgeDetector::resume(bool guardReturn) {
    if (m_process && m_continuous && !m_suspendPending && !m_armed && !m_resumePending) {
        m_suspended = false;
        m_resumePending = true;
        m_guardPending = guardReturn;
        if (m_prepared && !m_configurationPending)
            m_process->write(guardReturn ? "RESUME_GUARD\n" : "RESUME\n");
    }
}

void PortalEdgeDetector::suspend() {
    if (!m_process || !m_continuous || m_suspended) return;
    m_suspended = m_suspendPending = true;
    m_suspendLimit.start();
    if (m_prepared) m_process->write("PAUSE\n");
    // If setup is still pending, consume(ready) sends PAUSE instead of RESUME.
}

void PortalEdgeDetector::configureSides(QVector<int> sides, quint64 layoutGeneration) {
    std::sort(sides.begin(), sides.end());
    if (sides.size() > 2 || std::adjacent_find(sides.begin(), sides.end()) != sides.end() ||
        std::any_of(sides.begin(), sides.end(), [](int side) { return side < 0 || side > 3; })) {
        cancel(tr("Invalid peer edge assignments; disarmed"));
        return;
    }
    if (m_multiSides && m_sides == sides && m_layoutGeneration == layoutGeneration) return;
    m_multiSides = true;
    m_sides = std::move(sides);
    m_layoutGeneration = layoutGeneration;
    if (++m_configuration > (std::numeric_limits<uint>::max() - 4u) / 4u) {
        cancel(tr("Portal configuration generation exhausted; disarmed"));
        return;
    }
    m_configurationPending = true;
    // If replacement is already in flight, its matching acknowledgement starts
    // the latest desired configuration. Never overlap SetPointerBarriers.
    if (m_configurationSent) return;
    if (!m_process || !m_continuous || !m_prepared) return;
    if (m_armed || m_resumePending || m_suspendPending) suspend();
    else sendConfiguration();
}

void PortalEdgeDetector::sendConfiguration() {
    if (!m_process || !m_prepared || !m_configurationPending || m_configurationSent || m_suspendPending) return;
    m_configurationSent = true;
    m_sentConfiguration = m_configuration;
    m_suspendLimit.start();
    QStringList sides;
    for (const auto side : m_sides) sides.append(QString::number(side));
    m_process->write(QString("CONFIG %1 %2\n").arg(m_configuration)
        .arg(sides.isEmpty() ? QStringLiteral("-") : sides.join(',')).toUtf8());
}

void PortalEdgeDetector::consume(QProcess* process) {
    m_buffer += process->readAllStandardOutput();
    if (m_buffer.size() > 65536) {
        fail(tr("Invalid portal helper output; disarmed"));
        return;
    }
    while (m_buffer.contains('\n')) {
        const int end = m_buffer.indexOf('\n');
        const auto line = m_buffer.left(end);
        m_buffer.remove(0, end + 1);
        QJsonParseError error;
        const auto document = QJsonDocument::fromJson(line, &error);
        if (error.error != QJsonParseError::NoError || !document.isObject()) {
            fail(tr("Invalid portal helper response; disarmed"));
            return;
        }
        const auto row = document.object();
        const auto event = row.value("event").toString();
        if (m_multiSides && (event == "edge" || event == "guarded" || event == "armed") &&
            (m_configurationPending || row.value("configuration").toString() != QString::number(m_configuration)))
            continue; // Late events from replaced barriers cannot authorize a handoff.
        if (event == "heartbeat") {
            m_watchdog.start();
        } else if (event == "status") {
            emit statusMessage(row.value("message").toString().left(1024));
        } else if (event == "ready" && m_continuous && !m_prepared && !m_armed && !m_candidate) {
            m_prepared = true;
            m_lifetime.stop();
            emit statusMessage(tr("Desktop pointer approval ready; waiting for Flow and the local mouse"));
            if (m_process != process) return;
            if (m_suspended) process->write("PAUSE\n");
            else if (m_configurationPending) sendConfiguration();
            else if (m_resumePending) process->write(m_guardPending ? "RESUME_GUARD\n" : "RESUME\n");
        } else if (event == "configured" && m_multiSides && m_configurationPending && m_configurationSent &&
                   row.value("configuration").toString() == QString::number(m_sentConfiguration)) {
            if (!m_suspendPending) m_suspendLimit.stop();
            m_configurationSent = false;
            if (m_sentConfiguration != m_configuration) {
                sendConfiguration();
                continue;
            }
            m_configurationPending = false;
            m_armed = false;
            if (m_resumePending && !m_suspended && !m_sides.isEmpty())
                process->write(m_guardPending ? "RESUME_GUARD\n" : "RESUME\n");
        } else if (event == "armed" && m_prepared && !m_armed && !m_candidate && (!m_continuous || m_resumePending)) {
            if (m_multiSides && (m_configurationPending ||
                row.value("configuration").toString() != QString::number(m_configuration))) continue;
            m_armed = true;
            m_hasArmed = true;
            m_resumePending = false;
            if (m_continuous) m_lifetime.stop(); // Startup remains bounded; idle capture is not active capture.
            emit statusMessage(m_suspended ? tr("Capture arm superseded; waiting for suspension")
                               : m_continuous && m_guardPending ? tr("Return guard armed; next boundary activation will not switch")
                               : m_continuous ? tr("Automatic portal edge armed; Cancel pauses automation")
                                             : tr("Portal armed: one edge only; Cancel releases and disarms"));
        } else if (event == "paused" && m_continuous && m_prepared && m_suspendPending) {
            m_suspendLimit.stop();
            m_lifetime.stop();
            m_suspendPending = false;
            m_armed = m_resumePending = m_guardPending = false;
            emit statusMessage(tr("Pointer capture disabled; desktop approval retained"));
            if (m_configurationPending) sendConfiguration();
        } else if (event == "guarded" && m_continuous && m_armed && m_guardPending && !m_candidate) {
            if (m_multiSides && (m_configurationPending ||
                row.value("configuration").toString() != QString::number(m_configuration))) continue;
            if (m_multiSides) {
                const double barrier = row.value("barrierId").toDouble(-1);
                const double base = m_configuration * 4 + 1;
                if (barrier < base || barrier > base + 3 || barrier != std::floor(barrier) ||
                    !m_sides.contains(int(barrier - base))) {
                    fail(tr("Invalid return-guard barrier identity; disarmed")); return;
                }
            }
            m_armed = false;
            m_guardPending = false;
            if (!m_suspended) {
                emit statusMessage(tr("Return-edge guard released without switching"));
                emit guardReleased();
            }
        } else if (event == "edge" && m_multiSides && m_suspended && !m_armed) {
            continue; // An already released activation may race Disable/configuration.
        } else if (event == "edge" && m_armed && !m_candidate && row.value("position").isDouble()
                   && row.value("side").isDouble()) {
            const int side = row.value("side").toInt(-1);
            if (m_multiSides) {
                if (m_configurationPending || row.value("configuration").toString() != QString::number(m_configuration))
                    continue;
                if (!m_sides.contains(side) || row.value("side").toDouble() != side ||
                    row.value("barrierId").toDouble(-1) != m_configuration * 4 + side + 1) {
                    fail(tr("Invalid portal barrier identity; disarmed")); return;
                }
            } else if (side != m_side) {
                fail(tr("Unexpected portal edge side; disarmed")); return;
            }
            const double value = row.value("position").toDouble();
            if (!std::isfinite(value) || value < 0 || value > 1) {
                fail(tr("Invalid confirmed portal position; disarmed"));
                return;
            }
            if (m_continuous) {
                if (m_suspended) {
                    // This activation completed before PAUSE was acknowledged.
                    // It can never escape to the host-switch receiver.
                    m_armed = false;
                    m_guardPending = false;
                    emit statusMessage(tr("Late edge ignored while capture is suspending"));
                    if (m_process != process) return;
                    continue;
                }
                if (m_guardPending) {
                    fail(tr("Portal returned an edge instead of a return guard; disarmed"));
                    return;
                }
                // Continuous helper reports only AFTER Release + Disable complete.
                // Its session/EIS connection stays alive, but no capture is enabled.
                m_armed = false;
                qInfo() << "Portal edge confirmed: side=" << side << "position=" << value;
                emit edgeTriggered(side, side == 0 || side == 2 ? 0 : 1, value);
            } else {
                // One-shot helpers must also close their session before dispatch.
                m_candidate = value;
            }
        } else {
            fail(tr("Unexpected portal helper response; disarmed"));
            return;
        }
        if (m_process != process) return; // A synchronous edge receiver may cancel.
    }
}

QProcess* PortalEdgeDetector::detachHelper() {
    auto* process = std::exchange(m_process, nullptr); // Ignore late helper output/exits.
    m_candidate.reset();
    m_watchdog.stop();
    m_lifetime.stop();
    m_suspendLimit.stop();
    return process;
}

void PortalEdgeDetector::cancel(const QString& reason) {
    ++m_generation;
    if (!m_process)
        return;
    auto* process = detachHelper();
    process->write("CANCEL\n");
    QTimer::singleShot(750, process, [process] {
        if (process->state() != QProcess::NotRunning)
            process->kill();
        process->deleteLater();
    });
    emit activeChanged(false);
    emit statusMessage(reason);
}

void PortalEdgeDetector::fail(const QString& message) {
    if (!m_process)
        return;
    auto* process = detachHelper();
    process->kill();
    process->deleteLater();
    emit activeChanged(false);
    emit statusMessage(message);
}

#ifndef LOGI_FLOW_HAVE_PORTAL
int runPortalEdgeHelper(int, bool, bool, bool, bool) { return 1; }
#endif

}  // namespace logi::flow::ui
