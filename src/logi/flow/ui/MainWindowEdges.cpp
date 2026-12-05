#include "logi/flow/ui/ClipboardController.hpp"
#include "logi/flow/ui/EdgeDetector.hpp"
#include "logi/flow/ui/FlowWidgets.hpp"
#include "logi/flow/ui/MainWindow.hpp"
#include "logi/flow/ui/PeerPlacement.hpp"
#include "logi/flow/ui/PortalClipboard.hpp"
#include "logi/flow/ui/PortalEdgeDetector.hpp"
#include "logi/flow/ui/StatusLine.hpp"

#include <QCursor>
#include <QDateTime>
#include <QDebug>
#include <QGuiApplication>
#include <QScreen>
#include <QVector>

#include <algorithm>
#include <cmath>

namespace logi::flow::ui {

const PeerStatus* MainWindow::edgePeer(int side) const {
    const auto id = _peer_placements.peerAt(side);
    return id.isEmpty() ? nullptr : _status_model.status().findPeer(id);
}

bool MainWindow::matchesHandoffCommand(const QString& command) const {
    const auto fields = parseStatusLine(command);
    if (!fields.contains("peer-id"))
        return !_status_model.status().multiPeer();
    return _handoff && fields.value("peer-id") == _handoff->peerId &&
           fields.value("connection") == _handoff->connection &&
           fields.value("request-id") == QString::number(_handoff->request);
}

void MainWindow::beginPeerHandoff(const PeerStatus& peer, int direction, double position) {
    if (_handoff || _edge_auto.waitingForSwitchAck)
        return;
    const auto& status = _status_model.status();
    _handoff = Handoff{
        peer.id, peer.connection, status.daemonInstance, ++_next_handoff_request, _peer_placements.generation(), false};
    _edge_auto.waitingForSwitchAck = true;
    _handoff_limit.start();
    _clipboard_peer_id = peer.id;
    _clipboard_connection = peer.connection;
    _clipboard_daemon = status.daemonInstance;
    const auto pinned = *_handoff;
    _clipboard_controller->publishForHandoff(
        {
            .flowConnected = true,
            .peerIdentity = status.daemonInstance + '\n' + peer.id + '\n' + peer.connection,
            .pendingId = {},
            .peerId = peer.id,
            .connection = peer.connection,
        },
        [this, pinned, direction, position] {
            if (!_handoff || _handoff->request != pinned.request)
                return;
            const auto& current = _status_model.status();
            const auto* target = current.findPeer(pinned.peerId);
            if (!_daemon_connected || !current.daemonAvailable || !current.flowEnabled || current.handoffPending ||
                current.removalPending || !target || !target->switchable() || target->connection != pinned.connection ||
                current.daemonInstance != pinned.daemonInstance || _edge_auto.blocked ||
                pinned.layout != _peer_placements.generation() || _pending_enabled_state ||
                (_use_portal && current.localMouse != true)) {
                recoverMultiPeerHandoff(tr("Handoff became stale before switching"));
                return;
            }
            _handoff->switchSent = true;
            if (_use_portal)
                _edge_auto.away = true;
            sendControlCommand(QString("switch peer-id=%1 connection=%2 request-id=%3 direction=%4 pos=%5\n")
                                   .arg(pinned.peerId, pinned.connection)
                                   .arg(pinned.request)
                                   .arg(direction)
                                   .arg(position, 0, 'f', 6));
        });
}

void MainWindow::onEdgeTriggered(int side, int direction, double pos) {
    const QString sideName = edgeSideDisplayName(side);
    const QString dirName = direction == 0 ? QStringLiteral("reverse") : QStringLiteral("forward");
    _edge_label->setText(tr("Edge: %1 pos=%2").arg(sideName).arg(pos, 0, 'f', 3));

    if (_edge_test_only) {
        _log_view->append(tr("No-switch edge: %1 pos=%2 (host switching is off)").arg(sideName).arg(pos, 0, 'f', 6));
        if (_continuous_edge_test->isChecked()) {
            if (++_test_edges == 1) {
                _test_return_guard = true;
                _log_view->append(
                    tr("Continuous test: first edge passed; move inward and cross again for the return guard"));
                _test_resume_timer.start();
            } else {
                if (_test_guard_seen) {
                    _portal_detector->cancel(tr("Continuous no-switch test passed: edge, guard, edge; session closed"));
                    qInfo() << "Continuous no-switch portal test passed";
                } else
                    _portal_detector->cancel(tr("Missing return guard; continuous test failed"));
            }
        }
        return;
    }
    if (_use_clipboard_portal && _portal_clipboard->approvalPending()) {
        _edge_auto.returnGuard = true;
        _log_view->append(tr("Edge ignored during desktop approval; return guard required before switching"));
        return;
    }
    if (_edge_auto.edgeDispatchBlocked(_use_portal, _status_model.status().multiPeer(),
                                       _status_model.status().localMouse)) {
        _log_view->append(tr("Automatic edge ignored while paused, away or local ownership is unverified"));
        return;
    }

    if (_pending_enabled_state.has_value() || _edge_auto.waitingForSwitchAck) {
        _log_view->append(tr("Edge ignored while pausing or awaiting the previous host switch"));
        return;
    }

    if (_status_model.status().multiPeer()) {
        const auto* peer = edgePeer(side);
        if (!_daemon_connected || !_status_model.status().daemonAvailable || _status_model.status().handoffPending ||
            _status_model.status().removalPending || !_status_model.status().flowEnabled || !peer ||
            !peer->switchable() || !std::isfinite(pos) || pos < 0 || pos > 1) {
            _log_view->append(tr("Assigned edge unavailable; no other computer will be substituted"));
            if (_use_portal) {
                _edge_auto.returnGuard = true;
                _auto_resume_timer.start();
            }
            return;
        }
        beginPeerHandoff(*peer, direction, pos);
        return;
    }
    if (_status_model.status().protocolVersion >= 2 || _status_model.status().peers.size() > 1) {
        _log_view->append(tr("Switching multiple computers requires a protocol-v2 multi-peer service"));
        return;
    }

    if (!_status_model.status().connected || !_status_model.status().ready || !_status_model.status().paired) {
        _log_view->append(QString("[%1] Edge trigger (ignored, Flow not connected): %2 pos=%3")
                              .arg(QDateTime::currentDateTime().toString("HH:mm:ss"))
                              .arg(sideName)
                              .arg(pos, 0, 'f', 6));
        return;
    }

    if (!_status_model.status().flowEnabled || !_status_model.status().peerEnabled) {
        _log_view->append(QString("[%1] Edge trigger ignored: Flow service is paused")
                              .arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
        return;
    }

    const auto expectedSide = resolvedPeerPlacementSide();
    if (!expectedSide.has_value()) {
        _log_view->append(QString("[%1] Edge trigger ignored: peer side unknown (local=%2 peer=%3)")
                              .arg(QDateTime::currentDateTime().toString("HH:mm:ss"))
                              .arg(channelText(_status_model.status().localChannel, "—"),
                                   channelText(_status_model.primaryPeer().channel)));
        return;
    }

    if (side != expectedSide.value()) {
        _log_view->append(QString("[%1] Edge trigger ignored: %2 edge, peer is on %3 edge")
                              .arg(QDateTime::currentDateTime().toString("HH:mm:ss"))
                              .arg(sideName, edgeSideDisplayName(expectedSide.value())));
        return;
    }

    QString cmd = QString("switch direction=%1 pos=%2\n").arg(direction).arg(pos, 0, 'f', 6);

    _edge_auto.onSwitchDispatched(_use_portal);
    sendControlCommand(cmd);

    _log_view->append(QString("[%1] Edge trigger: %2 pos=%3")
                          .arg(QDateTime::currentDateTime().toString("HH:mm:ss"))
                          .arg(dirName)
                          .arg(pos, 0, 'f', 6));
}

void MainWindow::onEdgeDetectorError(const QString& message) {
    _log_view->append(
        QString("[%1] Edge detector error: %2").arg(QDateTime::currentDateTime().toString("HH:mm:ss")).arg(message));
    _edge_label->setText(tr("Edge detect: error"));
}

void MainWindow::onEdgeDetectorStatus(const QString& message) {
    _log_view->append(
        QString("[%1] Edge detector: %2").arg(QDateTime::currentDateTime().toString("HH:mm:ss")).arg(message));
}

void MainWindow::suspendAutomaticEdgesForFlowOff() {
    _edge_auto.away = _edge_auto.returning = _edge_auto.ownershipWait = false;
    _auto_resume_timer.stop();
    if (_portal_detector->isActive() && !_portal_detector->approvalPending()) {
        _edge_auto.returnGuard = true;
        _portal_detector->suspend();
        _edge_label->setText(tr("Flow off — capture paused, desktop approval retained"));
        updateEdgeControlVisibility();
        return;
    }
    if (_portal_detector->isActive())
        pauseAutomaticEdges(tr("Flow paused; portal edges disarmed"));
    else {
        _edge_label->setText(tr("Flow off — screen edges paused"));
        updateEdgeControlVisibility();
    }
}

void MainWindow::pauseAutomaticEdges(const QString& reason) {
    const bool shouldBlock =
        !_edge_test_only && (_portal_detector->isActive() || _status_model.hasStatus() || _edge_auto.away);
    _edge_auto.pause(shouldBlock);
    _auto_resume_timer.stop();
    _portal_detector->cancel(reason);
    _edge_label->setText(reason);
    updateEdgeControlVisibility();
}

void MainWindow::recoverMultiPeerHandoff(const QString& reason) {
    _handoff.reset();
    _handoff_limit.stop();
    _clipboard_peer_id.clear();
    _clipboard_controller->clearTarget();
    const auto disposition =
        _edge_auto.beginMultiPeerRecovery(_use_portal, _edge_test_only, _portal_detector->isActive());
    if (disposition == EdgeAutomationState::RecoveryDisposition::PauseRequired) {
        pauseAutomaticEdges(reason);
        return;
    }
    if (disposition == EdgeAutomationState::RecoveryDisposition::SuspendAndWait) {
        _portal_detector->suspend();
        _auto_resume_timer.start();
        _edge_label->setText(reason + tr(" — waiting for local mouse and a guarded edge"));
    }
    onEdgeDetectorStatus(reason);
}

void MainWindow::updateAutomaticEdges() {
    updateClipboardStartup();
    updateEdgeControlVisibility();
    if (_use_clipboard_portal && _portal_clipboard->approvalPending())
        return;
    if (!_edge_auto.canRunAutoUpdate(_edge_test_only, _use_portal, PortalEdgeDetector::compiledIn(),
                                     _status_model.hasStatus(), _pending_enabled_state))
        return;
    const auto& status = _status_model.status();
    if (!_daemon_connected) {
        if (_portal_detector->isActive() && !_portal_detector->isSuspended())
            pauseAutomaticEdges(tr("Local service unavailable; portal edges disarmed"));
        else
            _edge_label->setText(tr("Local service unavailable — screen edges paused"));
        return;
    }
    if (!status.flowEnabled || _pending_enabled_state == false) {
        suspendAutomaticEdgesForFlowOff();
        return;
    }
    if (status.multiPeer() && (status.handoffPending || status.removalPending)) {
        _edge_auto.returnGuard = true;
        if (_portal_detector->isActive())
            _portal_detector->suspend();
        _edge_label->setText(tr("Flow handoff/removal in progress — capture paused, desktop approval retained"));
        return;
    }
    const auto side = resolvedPeerPlacementSide();
    const bool multiPeer = status.multiPeer();
    if (!multiPeer && (status.protocolVersion >= 2 || status.peers.size() > 1)) {
        if (_portal_detector->isActive())
            _portal_detector->suspend();
        _edge_label->setText(tr("Multi-peer targeting is unsupported by this service; switching is off"));
        return;
    }
    if (multiPeer)
        _portal_detector->configureSides(_peer_placements.sides(), _peer_placements.generation());

    if (!_portal_detector->isActive())
        _portal_detector->start(side.value_or(EdgeDetector::Right), true, _edge_auto.returnGuard, true, true);
    if ((!multiPeer && !side) || (multiPeer && _peer_placements.sides().isEmpty())) {
        _edge_label->setText(tr("Desktop approval pending/ready; screen edges waiting for peer layout"));
        return;
    }
    const bool ready =
        multiPeer ? std::ranges::any_of(status.peers,
                                        [this](const auto& peer) {
                                            return peer.switchable() && _peer_placements.side(peer.id).has_value();
                                        })
                  : status.connected && status.ready && status.paired && status.peerEnabled;
    if (!ready) {
        if (multiPeer && _portal_detector->hasArmed())
            _portal_detector->suspend();
        _edge_label->setText(tr("Desktop approval pending/ready; screen edges waiting for Flow readiness"));
        return;
    }
    if (_edge_auto.away || _edge_auto.waitingForSwitchAck)
        return;
    if (status.localMouse != true) {
        if (_portal_detector->isActive() && _portal_detector->hasArmed()) {
            if (_edge_auto.onOwnershipUnconfirmed())
                qInfo() << "Mouse ownership unconfirmed: suspending capture without discarding desktop approval";
            _portal_detector->suspend();
            _edge_label->setText(tr("Mouse ownership unconfirmed — capture paused, desktop approval retained"));
        } else {
            _edge_label->setText(tr("Automatic edges waiting for the configured mouse on Linux"));
        }
        return;
    }
    if (_auto_resume_timer.isActive())
        return;
    const auto completed = _edge_auto.completeUnguardedRecovery();
    if (completed.ownershipRecovered)
        qInfo() << "Mouse ownership recovery completed: local confirmation and return guard passed";
    if (completed.returnCompleted)
        qInfo() << "Automatic return completed: guard released and local mouse confirmed";
    if (_portal_detector->isActive())
        _portal_detector->resume(_edge_auto.returnGuard);
}

void MainWindow::updateClipboardStartup() {
    if (_edge_test_only || !_use_clipboard_portal)
        return;
    const bool flowOn = _daemon_connected && _status_model.hasStatus() && _status_model.status().flowEnabled &&
                        _pending_enabled_state != false;
    _clipboard_portal_button->setEnabled(!_portal_detector->approvalPending() &&
                                         (flowOn || _portal_clipboard->requested()));

    if (!flowOn && _portal_clipboard->approvalPending()) {
        _portal_clipboard->stop();
        return;
    }
    if (_clipboard_startup.takeRequest(
            flowOn && _clipboard_startup_check->isChecked() && !_portal_clipboard->requested(),
            _portal_detector->approvalPending())) {
        _log_view->append(tr("Startup desktop setup: clipboard approval first, then pointer approval"));
        _portal_clipboard->start();
    }
}

void MainWindow::configureEdgeBackend() {
    if (_status_model.hasStatus())
        pauseAutomaticEdges(tr("Edge backend changed; resume manually"));
    _portal_detector->cancel(tr("Edge backend changed; disarmed"));
    _edge_detector->stop();
    _use_portal = _edge_backend_combo->currentData().toString() == QStringLiteral("portal");
    updateEdgeControlVisibility();
    if (_use_portal) {
        if (!_edge_test_only)
            _edge_detector->refreshDeviceCandidates();
        _edge_label->setText(PortalEdgeDetector::compiledIn()
                                 ? (_edge_test_only ? tr("Portal test — Arm requests pointer permission; no switching")
                                                    : tr("Flow on requests desktop pointer approval automatically"))
                                 : tr("Portal unavailable in this build — automatic edges remain off"));
    } else {
        const bool active = _edge_detector->start();
        _edge_label->setText(active ? tr("Evdev: native X11 position confirmation active")
                                    : tr("Evdev cannot confirm global position; select portal edges"));
    }
    populateInputDeviceCombo();
}

bool MainWindow::canRetryAutomaticEdges() const {
    const auto& status = _status_model.status();
    return _edge_auto.canRetryManually(_edge_test_only, _use_portal, PortalEdgeDetector::compiledIn(),
                                       _portal_detector && _portal_detector->isActive(), _daemon_connected,
                                       status.daemonAvailable, status.flowEnabled, _pending_enabled_state);
}

void MainWindow::updateEdgeControlVisibility() {
    _portal_arm_button->setVisible(_edge_test_only && _use_portal);
    _portal_arm_button->setEnabled(PortalEdgeDetector::compiledIn());
    _continuous_edge_test->setVisible(_edge_test_only);
    _continuous_edge_test->setEnabled(_edge_test_only && _use_portal && PortalEdgeDetector::compiledIn());
    _retry_edges_button->setVisible(canRetryAutomaticEdges());
    updatePermissionSummary();
}

void MainWindow::retryAutomaticEdges() {
    if (_retry_edges_button->isHidden() || _portal_detector->isActive() ||
        (_use_clipboard_portal && _portal_clipboard->approvalPending()))
        return;
    _handoff.reset();
    _handoff_limit.stop();
    _edge_auto.beginRetry();
    _auto_resume_timer.stop();
    updateAutomaticEdges();
}

void MainWindow::positionCursorFromPeerFlow(int direction, double pos, std::optional<int> sourceSide) {
    if (!std::isfinite(pos))
        return;
    if (_use_portal && !_edge_test_only) {
        if (_edge_auto.onPeerReturn(_portal_detector->isActive(), _portal_detector->hasArmed()))
            qInfo() << "Automatic return: waiting for local mouse confirmation with capture disabled";
        _auto_resume_timer.start();
        _log_view->append(_edge_auto.blocked || !_portal_detector->isActive()
                              ? tr("Peer returned: automatic edges are paused")
                              : tr("Peer returned: automatic edges resume after a guarded boundary activation"));
        return;
    }
    _portal_detector->cancel(tr("Peer returned: portal edges paused; rearm manually"));
    if (!EdgeDetector::supportsSystemCursorPosition() || _use_portal) {
        _log_view->append(
            tr("Peer returned: no cursor warp attempted; rearm portal edges manually. "
               "The compositor has not confirmed a new cursor position."));
        return;
    }
    const int placementSide =
        (sourceSide ? sourceSide : resolvedPeerPlacementSide())
            .value_or(direction == EdgeDetector::Reverse ? EdgeDetector::Left : EdgeDetector::Right);
    QVector<QRect> screens;
    for (auto* screen : QGuiApplication::screens())
        screens.append(screen->geometry());
    const auto placement = peerCursorPlacement(screens, placementSide, pos);
    if (!placement)
        return;
    const int x = placement->cursor.x();
    const int y = placement->cursor.y();
    const auto& total = placement->total;
    const auto& targetScreen = placement->screen;
    pos = placement->position;
    QCursor::setPos(x, y);
    if (_edge_detector)
        _edge_detector->setCursorPosition(static_cast<double>(x - total.left()), static_cast<double>(y - total.top()),
                                          true);
    _log_view->append(
        QString("[%1] Peer Flow positioned cursor: side=%2 direction=%3 pos=%4 -> x=%5 y=%6 screen=%7,%8 %9x%10")
            .arg(QDateTime::currentDateTime().toString("HH:mm:ss"))
            .arg(placementSide)
            .arg(direction)
            .arg(pos, 0, 'f', 6)
            .arg(x)
            .arg(y)
            .arg(targetScreen.x())
            .arg(targetScreen.y())
            .arg(targetScreen.width())
            .arg(targetScreen.height()));
}

}
