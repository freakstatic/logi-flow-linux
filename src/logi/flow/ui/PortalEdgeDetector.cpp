#include "logi/flow/ui/PortalEdgeDetector.hpp"

#include "logi/flow/ui/EdgeSide.hpp"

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
    const auto right = static_cast<qint64>(zone.x()) + zone.width();
    const auto bottom = static_cast<qint64>(zone.y()) + zone.height();
    if (right > std::numeric_limits<int>::max() || bottom > std::numeric_limits<int>::max())
        return std::nullopt;
    switch (side) {
        case 0:
            return PortalBarrier{zone.x(), zone.y(), zone.x(), static_cast<int>(bottom - 1)};
        case 1:
            return PortalBarrier{static_cast<int>(right), zone.y(), static_cast<int>(right),
                                 static_cast<int>(bottom - 1)};
        case 2:
            return PortalBarrier{zone.x(), zone.y(), static_cast<int>(right - 1), zone.y()};
        case 3:
            return PortalBarrier{zone.x(), static_cast<int>(bottom), static_cast<int>(right - 1),
                                 static_cast<int>(bottom)};
        default:
            return std::nullopt;
    }
}

bool validPortalZones(const QVector<QRect>& zones) {
    constexpr qsizetype kMaxPortalZones{64};
    if (zones.isEmpty() || zones.size() > kMaxPortalZones)
        return false;
    for (qsizetype i = 0; i < zones.size(); ++i) {
        const QRect& z = zones[i];
        if (!portalBarrier(z, 0))
            return false;
        for (qsizetype j = i + 1; j < zones.size(); ++j) {
            if (z.intersects(zones[j]))
                return false;
        }
    }
    return true;
}

QVector<ZoneBarrier> portalBarriers(const QVector<QRect>& zones, int side) {
    if (!validPortalZones(zones) || side < 0 || side > 3)
        return {};
    QVector<ZoneBarrier> result;
    for (qsizetype i = 0; i < zones.size(); ++i) {
        const QRect& z = zones[i];
        const qint64 zRight = static_cast<qint64>(z.x()) + z.width();
        const qint64 zBottom = static_cast<qint64>(z.y()) + z.height();
        bool blocked = false;
        for (qsizetype j = 0; j < zones.size(); ++j) {
            if (i == j)
                continue;
            const QRect& o = zones[j];
            const qint64 oRight = static_cast<qint64>(o.x()) + o.width();
            const qint64 oBottom = static_cast<qint64>(o.y()) + o.height();
            const bool verticalOverlap = o.top() <= z.bottom() && z.top() <= o.bottom();
            const bool horizontalOverlap = o.left() <= z.right() && z.left() <= o.right();
            if ((side == 0 && oRight <= z.x() && verticalOverlap) ||
                (side == 1 && o.x() >= zRight && verticalOverlap) ||
                (side == 2 && oBottom <= z.y() && horizontalOverlap) ||
                (side == 3 && o.y() >= zBottom && horizontalOverlap)) {
                blocked = true;
                break;
            }
        }
        if (blocked)
            continue;
        if (const auto barrier = portalBarrier(z, side))
            result.append({z, *barrier});
    }
    return result;
}

std::optional<double> portalEdgePosition(const QRect& zone, int side, const QPointF& position) {
    if (!portalBarrier(zone, side) || !std::isfinite(position.x()) || !std::isfinite(position.y()))
        return std::nullopt;

    const double value =
        side < 2 ? (position.y() - zone.y()) / (zone.height() - 1.0) : (position.x() - zone.x()) / (zone.width() - 1.0);
    return std::clamp(value, 0.0, 1.0);
}

PortalEdgeDetector::PortalEdgeDetector(QObject* parent)
    : QObject(parent), _program(QCoreApplication::applicationFilePath()) {
    _watchdog.setSingleShot(true);
    _watchdog.setInterval(2000);
    _lifetime.setSingleShot(true);
    _lifetime.setInterval(150000);
    _suspend_limit.setSingleShot(true);
    _suspend_limit.setInterval(1000);
    connect(&_watchdog, &QTimer::timeout, this, [this] { fail(tr("Portal helper stopped responding; disarmed")); });
    connect(&_lifetime, &QTimer::timeout, this, [this] { fail(tr("Portal trial time limit; disarmed")); });
    connect(&_suspend_limit, &QTimer::timeout, this,
            [this] { fail(tr("Portal capture did not suspend in time; disarmed")); });
    connect(this, &PortalEdgeDetector::statusMessage, this,
            [](const QString& message) { qInfo().noquote() << "Portal edge:" << message; });
}

PortalEdgeDetector::~PortalEdgeDetector() {
    for (auto* process : findChildren<QProcess*>()) {
        process->disconnect(this);
        process->kill();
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
    _buffer.clear();
    _candidate.reset();
    _armed = false;
    _continuous = continuous;
    _prepared = !(continuous && prepareOnly);
    _has_armed = false;
    _suspended = _suspend_pending = false;
    _suspend_limit.stop();
    _resume_pending = continuous && !prepareOnly;
    _guard_pending = continuous && guardReturn;
    _side = side;
    if (_multi_sides) {
        _configuration_pending = true;
        _configuration_sent = false;
    }
    const auto generation = ++_generation;
    auto* process = new QProcess(this);
    _process = process;
    connect(process, &QProcess::readyReadStandardOutput, this, [this, process] {
        if (_process == process)
            consume(process);
    });
    connect(process, &QProcess::readyReadStandardError, this, [process] { process->readAllStandardError(); });
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError error) {
        if (_process == process && error == QProcess::FailedToStart)
            fail(tr("Could not start portal helper"));
    });
    connect(process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [this, process, generation](int code, QProcess::ExitStatus status) {
                if (_process != process) {
                    process->deleteLater();
                    return;
                }
                consume(process);
                if (_process != process)
                    return;
                if (!_buffer.isEmpty()) {
                    fail(tr("Incomplete portal helper response; disarmed"));
                    return;
                }
                const auto candidate = _candidate;
                const int side = _side;
                detachHelper();
                process->deleteLater();
                emit activeChanged(false);
                if (code == 0 && status == QProcess::NormalExit && candidate && generation == _generation) {
                    emit statusMessage(tr("Portal edge confirmed and released; rearm manually"));
                    qInfo() << "Portal edge confirmed: side=" << side << "position=" << *candidate;
                    emit edgeTriggered(side, side == 0 || side == 2 ? 0 : 1, *candidate);
                } else {
                    emit statusMessage(_continuous ? tr("Portal session ended; automatic edges paused")
                                                   : tr("Portal disarmed; press Arm to request a new session"));
                }
            });
    emit activeChanged(true);
    emit statusMessage(continuous ? tr("Requesting pointer permission for automatic edges")
                                  : tr("Requesting pointer permission (one-shot, 40-second arm limit)"));
    _watchdog.start();
    _lifetime.start();
    QStringList arguments{
        continuous ? QStringLiteral("--portal-edge-helper-continuous") : QStringLiteral("--portal-edge-helper"),
        QString::number(side)};
    if (continuous && guardReturn)
        arguments.append(QStringLiteral("guard"));
    if (continuous && rememberPermission)
        arguments.append(QStringLiteral("remember"));
    if (continuous && prepareOnly)
        arguments.append(QStringLiteral("prepare"));
    process->start(_program, arguments);
}

void PortalEdgeDetector::resume(bool guardReturn) {
    if (_process && _continuous && !_suspend_pending && !_armed && !_resume_pending) {
        _suspended = false;
        _resume_pending = true;
        _guard_pending = guardReturn;
        if (_prepared && !_configuration_pending)
            _process->write(guardReturn ? "RESUME_GUARD\n" : "RESUME\n");
    }
}

void PortalEdgeDetector::suspend() {
    if (!_process || !_continuous || _suspended)
        return;
    _suspended = _suspend_pending = true;
    _suspend_limit.start();
    if (_prepared)
        _process->write("PAUSE\n");
}

void PortalEdgeDetector::configureSides(QVector<int> sides, quint64 layoutGeneration) {
    std::ranges::sort(sides);
    if (sides.size() > 2 || std::ranges::adjacent_find(sides) != sides.end() ||
        std::ranges::any_of(sides, [](int side) { return !toEdgeSide(side).has_value(); })) {
        cancel(tr("Invalid peer edge assignments; disarmed"));
        return;
    }
    if (_multi_sides && _sides == sides && _layout_generation == layoutGeneration)
        return;
    _multi_sides = true;
    _sides = std::move(sides);
    _layout_generation = layoutGeneration;
    if (++_configuration > kMaxPortalConfiguration) {
        cancel(tr("Portal configuration generation exhausted; disarmed"));
        return;
    }
    _configuration_pending = true;

    if (_configuration_sent)
        return;
    if (!_process || !_continuous || !_prepared)
        return;
    if (_armed || _resume_pending || _suspend_pending)
        suspend();
    else
        sendConfiguration();
}

void PortalEdgeDetector::sendConfiguration() {
    if (!_process || !_prepared || !_configuration_pending || _configuration_sent || _suspend_pending)
        return;
    _configuration_sent = true;
    _sent_configuration = _configuration;
    _suspend_limit.start();
    QStringList sides;
    for (const auto side : _sides)
        sides.append(QString::number(side));
    _process->write(QString("CONFIG %1 %2\n")
                        .arg(_configuration)
                        .arg(sides.isEmpty() ? QStringLiteral("-") : sides.join(','))
                        .toUtf8());
}

void PortalEdgeDetector::consume(QProcess* process) {
    _buffer += process->readAllStandardOutput();
    if (_buffer.size() > 65536) {
        fail(tr("Invalid portal helper output; disarmed"));
        return;
    }
    while (_buffer.contains('\n')) {
        const qsizetype end = _buffer.indexOf('\n');
        const auto line = _buffer.left(end);
        _buffer.remove(0, end + 1);
        QJsonParseError error;
        const auto document = QJsonDocument::fromJson(line, &error);
        if (error.error != QJsonParseError::NoError || !document.isObject()) {
            fail(tr("Invalid portal helper response; disarmed"));
            return;
        }
        const auto row = document.object();
        const auto event = row.value("event").toString();
        if (_multi_sides && (event == "edge" || event == "guarded" || event == "armed") &&
            (_configuration_pending || row.value("configuration").toString() != QString::number(_configuration)))
            continue;
        if (event == "heartbeat") {
            _watchdog.start();
        } else if (event == "status") {
            emit statusMessage(row.value("message").toString().left(1024));
        } else if (event == "ready" && _continuous && !_prepared && !_armed && !_candidate) {
            _prepared = true;
            _lifetime.stop();
            emit statusMessage(tr("Desktop pointer approval ready; waiting for Flow and the local mouse"));
            if (_process != process)
                return;
            if (_suspended)
                process->write("PAUSE\n");
            else if (_configuration_pending)
                sendConfiguration();
            else if (_resume_pending)
                process->write(_guard_pending ? "RESUME_GUARD\n" : "RESUME\n");
        } else if (event == "configured" && _multi_sides && _configuration_pending && _configuration_sent &&
                   row.value("configuration").toString() == QString::number(_sent_configuration)) {
            if (!_suspend_pending)
                _suspend_limit.stop();
            _configuration_sent = false;
            if (_sent_configuration != _configuration) {
                sendConfiguration();
                continue;
            }
            _configuration_pending = false;
            _armed = false;
            if (_resume_pending && !_suspended && !_sides.isEmpty())
                process->write(_guard_pending ? "RESUME_GUARD\n" : "RESUME\n");
        } else if (event == "armed" && _prepared && !_armed && !_candidate && (!_continuous || _resume_pending)) {
            if (_multi_sides &&
                (_configuration_pending || row.value("configuration").toString() != QString::number(_configuration)))
                continue;
            _armed = true;
            _has_armed = true;
            _resume_pending = false;
            if (_continuous)
                _lifetime.stop();
            emit statusMessage(_suspended ? tr("Capture arm superseded; waiting for suspension")
                               : _continuous && _guard_pending
                                   ? tr("Return guard armed; next boundary activation will not switch")
                               : _continuous ? tr("Automatic portal edge armed; Cancel pauses automation")
                                             : tr("Portal armed: one edge only; Cancel releases and disarms"));
        } else if (event == "paused" && _continuous && _prepared && _suspend_pending) {
            _suspend_limit.stop();
            _lifetime.stop();
            _suspend_pending = false;
            _armed = _resume_pending = _guard_pending = false;
            emit statusMessage(tr("Pointer capture disabled; desktop approval retained"));
            if (_configuration_pending)
                sendConfiguration();
        } else if (event == "guarded" && _continuous && _armed && _guard_pending && !_candidate) {
            if (_multi_sides &&
                (_configuration_pending || row.value("configuration").toString() != QString::number(_configuration)))
                continue;
            if (_multi_sides) {
                const double barrier = row.value("barrierId").toDouble(-1);
                const auto decoded =
                    barrier >= 0 && barrier <= static_cast<double>(std::numeric_limits<std::uint32_t>::max()) &&
                            barrier == std::floor(barrier)
                        ? edgeSideFromPortalBarrier(static_cast<std::uint32_t>(_configuration),
                                                    static_cast<std::uint32_t>(barrier))
                        : std::nullopt;
                if (!decoded || !_sides.contains(toInt(*decoded))) {
                    fail(tr("Invalid return-guard barrier identity; disarmed"));
                    return;
                }
            }
            _armed = false;
            _guard_pending = false;
            if (!_suspended) {
                emit statusMessage(tr("Return-edge guard released without switching"));
                emit guardReleased();
            }
        } else if (event == "edge" && _multi_sides && _suspended && !_armed) {
            continue;
        } else if (event == "edge" && _armed && !_candidate && row.value("position").isDouble() &&
                   row.value("side").isDouble()) {
            const int side = row.value("side").toInt(-1);
            if (_multi_sides) {
                if (_configuration_pending || row.value("configuration").toString() != QString::number(_configuration))
                    continue;
                const auto edgeSide = toEdgeSide(side);
                if (!edgeSide || !_sides.contains(side) || row.value("side").toDouble() != side ||
                    row.value("barrierId").toDouble(-1) !=
                        static_cast<double>(portalBarrierId(static_cast<std::uint32_t>(_configuration), *edgeSide))) {
                    fail(tr("Invalid portal barrier identity; disarmed"));
                    return;
                }
            } else if (side != _side) {
                fail(tr("Unexpected portal edge side; disarmed"));
                return;
            }
            const double value = row.value("position").toDouble();
            if (!std::isfinite(value) || value < 0 || value > 1) {
                fail(tr("Invalid confirmed portal position; disarmed"));
                return;
            }
            if (_continuous) {
                if (_suspended) {
                    _armed = false;
                    _guard_pending = false;
                    emit statusMessage(tr("Late edge ignored while capture is suspending"));
                    if (_process != process)
                        return;
                    continue;
                }
                if (_guard_pending) {
                    fail(tr("Portal returned an edge instead of a return guard; disarmed"));
                    return;
                }

                _armed = false;
                qInfo() << "Portal edge confirmed: side=" << side << "position=" << value;
                emit edgeTriggered(side, side == 0 || side == 2 ? 0 : 1, value);
            } else {
                _candidate = value;
            }
        } else {
            fail(tr("Unexpected portal helper response; disarmed"));
            return;
        }
        if (_process != process)
            return;
    }
}

QProcess* PortalEdgeDetector::detachHelper() {
    auto* process = std::exchange(_process, nullptr);
    _candidate.reset();
    _watchdog.stop();
    _lifetime.stop();
    _suspend_limit.stop();
    return process;
}

void PortalEdgeDetector::cancel(const QString& reason) {
    ++_generation;
    if (!_process)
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
    if (!_process)
        return;
    auto* process = detachHelper();
    process->kill();
    process->deleteLater();
    emit activeChanged(false);
    emit statusMessage(message);
}

#ifndef LOGI_FLOW_HAVE_PORTAL
int runPortalEdgeHelper(int, bool, bool, bool, bool) {
    return 1;
}
#endif

}
