#include "logi/flow/ui/MainWindow.hpp"

#include "logi/flow/ui/AddComputerDialog.hpp"
#include "logi/flow/ui/ClipboardController.hpp"
#include "logi/flow/ui/DaemonControlClient.hpp"
#include "logi/flow/ui/DaemonManager.hpp"
#include "logi/flow/ui/EdgeDetector.hpp"
#include "logi/flow/ui/FlowWidgets.hpp"
#include "logi/flow/ui/PortalClipboard.hpp"
#include "logi/flow/ui/PortalEdgeDetector.hpp"
#include "logi/flow/ui/QtClipboardAccess.hpp"
#include "logi/flow/ui/SettingsDialog.hpp"
#include "logi/flow/ui/TopologyCanvas.hpp"

#include <QClipboard>
#include <QDateTime>
#include <QDebug>
#include <QEvent>
#include <QGuiApplication>
#include <QScreen>
#include <QTimer>
#include <QVector>

#include <algorithm>
#include <utility>

namespace logi::flow::ui {

MainWindow::MainWindow(QWidget* parent, bool edgeTestOnly)
    : QMainWindow(parent),
      _portal_clipboard(new PortalClipboard(this)),
      _edge_test_only(edgeTestOnly),
      _daemon_manager(new DaemonManager(this)),
      _control_client(new DaemonControlClient(this)),
      _poll_timer(new QTimer(this)),
      _edge_detector(new EdgeDetector(this)),
      _portal_detector(new PortalEdgeDetector(this)) {
    _use_clipboard_portal = !edgeTestOnly && PortalClipboard::compiledIn() &&
                            QGuiApplication::platformName().startsWith(QStringLiteral("wayland"));
    applyDarkWindowPalette();
    setupUi();
    _clipboard_controller = new ClipboardController(
        {
            .send =
                [this](const QString& command, ClipboardController::Completion complete) {
                    if (_edge_test_only) {
                        complete(false, QString());
                        return;
                    }
                    _control_client->send(command, static_cast<quint16>(_daemon_manager->controlPort()), 10000,
                                          [complete = std::move(complete)](const DaemonControlReply& reply) {
                                              complete(reply.transportSucceeded, reply.text);
                                          });
                },
            .clipboard = _use_clipboard_portal ? _portal_clipboard->access() : qtClipboardAccess(),
        },
        this);
    connect(_clipboard_controller, &ClipboardController::logMessage, _log_view, &QTextEdit::append);
    connect(_clipboard_controller, &ClipboardController::statusMessage, _clipboard_label, &QLabel::setText);
    connect(_portal_clipboard, &PortalClipboard::statusChanged, this, [this] {
        _clipboard_portal_button->setText(_portal_clipboard->approvalPending() ? tr("Cancel clipboard approval")
                                          : _portal_clipboard->requested()     ? tr("Disable background clipboard")
                                                                               : tr("Retry clipboard approval"));
        if (_use_clipboard_portal)
            _clipboard_label->setText(_portal_clipboard->status());

        QTimer::singleShot(0, this, &MainWindow::updateAutomaticEdges);
    });
    if (_use_clipboard_portal)
        connect(_portal_clipboard, &PortalClipboard::localChanged, _clipboard_controller,
                &ClipboardController::localChanged);
    loadPeerPlacementPreference();
    _next_handoff_request = static_cast<quint64>(QDateTime::currentMSecsSinceEpoch()) * 1000;
    _handoff_limit.setSingleShot(true);
    _handoff_limit.setInterval(10000);
    connect(&_handoff_limit, &QTimer::timeout, this, [this] {
        if (!_edge_auto.waitingForSwitchAck)
            return;
        recoverMultiPeerHandoff(tr("Host switch acknowledgement timed out"));
    });
    _auto_resume_timer.setSingleShot(true);
    _auto_resume_timer.setInterval(1000);
    connect(&_auto_resume_timer, &QTimer::timeout, this, &MainWindow::updateAutomaticEdges);
    _test_resume_timer.setSingleShot(true);
    _test_resume_timer.setInterval(1000);
    connect(&_test_resume_timer, &QTimer::timeout, this, [this] {
        if (_edge_test_only && _continuous_edge_test->isChecked() && _portal_detector->isActive())
            _portal_detector->resume(_test_return_guard);
    });
    connect(_portal_detector, &PortalEdgeDetector::guardReleased, this, [this] {
        if (_edge_test_only && _continuous_edge_test->isChecked()) {
            if (_test_edges != 1 || !_test_return_guard) {
                _portal_detector->cancel(tr("Unexpected return guard; continuous test failed"));
                return;
            }
            _test_return_guard = false;
            _test_guard_seen = true;
            _log_view->append(tr("Continuous test: return guard passed; move inward and cross the edge once more"));
            _test_resume_timer.start();
            return;
        }
        _edge_auto.onGuardReleased();
        _auto_resume_timer.start();
    });

    _edge_detector->setPreferredDevice(QString());

    _poll_timer->setInterval(100);
    connect(_poll_timer, &QTimer::timeout, this, &MainWindow::onPollStatus);

    connect(_edge_detector, &EdgeDetector::edgeTriggered, this, &MainWindow::onEdgeTriggered);
    connect(_edge_detector, &EdgeDetector::errorOccurred, this, &MainWindow::onEdgeDetectorError);
    connect(_edge_detector, &EdgeDetector::statusMessage, this, &MainWindow::onEdgeDetectorStatus);
    connect(_portal_detector, &PortalEdgeDetector::edgeTriggered, this, &MainWindow::onEdgeTriggered);
    connect(_portal_detector, &PortalEdgeDetector::statusMessage, this, [this](const QString& text) {
        _edge_label->setText(text);
        onEdgeDetectorStatus(text);
    });
    connect(_portal_detector, &PortalEdgeDetector::activeChanged, this, [this](bool active) {
        if (!active)
            _test_resume_timer.stop();
        if (!_edge_test_only) {
            if (!active)
                _edge_auto.blocked = true;
        } else
            _portal_arm_button->setText(active ? tr("Cancel portal edge") : tr("Arm portal edge"));
        updateEdgeControlVisibility();
    });
    if (!_edge_test_only && !_use_clipboard_portal)
        connect(QGuiApplication::clipboard(), &QClipboard::dataChanged, _clipboard_controller,
                &ClipboardController::localChanged);

    connect(_daemon_manager, &DaemonManager::daemonReachable, this, &MainWindow::onDaemonReachable);
    connect(_daemon_manager, &DaemonManager::daemonStarted, this, &MainWindow::onDaemonStarted);
    connect(_daemon_manager, &DaemonManager::daemonStopped, this, &MainWindow::onDaemonStopped);
    connect(_daemon_manager, &DaemonManager::errorOccurred, this, &MainWindow::onDaemonError);
    connect(_daemon_manager, &DaemonManager::hidDevicesEnumerated, this, &MainWindow::onHidDevicesEnumerated);
    connect(_daemon_manager, &DaemonManager::configuredDevicesEnumerated, this,
            &MainWindow::onConfiguredDevicesEnumerated);
    connect(_daemon_manager, &DaemonManager::deviceCommandFinished, this, &MainWindow::onDeviceCommandFinished);

    configureEdgeBackend();
    for (auto* screen : QGuiApplication::screens())
        connect(screen, &QScreen::geometryChanged, this,
                [this] { pauseAutomaticEdges(tr("Display geometry changed; resume portal edges manually")); });
    connect(qGuiApp, &QGuiApplication::screenAdded, this, [this](QScreen* screen) {
        pauseAutomaticEdges(tr("Display added; resume portal edges manually"));
        connect(screen, &QScreen::geometryChanged, this,
                [this] { pauseAutomaticEdges(tr("Display geometry changed; resume portal edges manually")); });
    });
    connect(qGuiApp, &QGuiApplication::screenRemoved, this,
            [this] { pauseAutomaticEdges(tr("Display removed; resume portal edges manually")); });

    populateInputDeviceCombo();
    refreshHidDevices();

    if (!_edge_test_only)
        QTimer::singleShot(500, this, [this]() {
            _daemon_manager->ensureDaemonRunning();
            _poll_timer->start();
            onPollStatus();
        });
    else {
        _status_label->setText(tr("Test mode"));
        _status_label->setToolTip(tr("Edge test only — daemon, host switching and clipboard operations are disabled"));
        _status_label->show();
        _placement_label->setText(tr("Pointer testing only — host switching is disabled"));
        _placement_label->show();
        _log_view->append(tr("Edge-test-only mode: daemon, HID and clipboard operations are disabled."));
        const QVector<QWidget*> controls{_flow_toggle_btn, _unpair_btn, _refresh_devices_btn, _daemon_toggle_btn,
                                         _flow_keyboard_combo};
        for (auto* control : controls)
            control->setEnabled(false);
    }
}

MainWindow::~MainWindow() {
    if (_topology_canvas)
        _topology_canvas->clearDragCallbacks();
    _portal_detector->cancel();
    if (_edge_detector)
        _edge_detector->stop();
    _poll_timer->stop();
}

void MainWindow::changeEvent(QEvent* event) {
    QMainWindow::changeEvent(event);
    if (event->type() == QEvent::WindowStateChange) {
        const bool maximized = isMaximized();
        const bool flushFrame = maximized || isFullScreen();
        if (auto* root = centralWidget()) {
            setDynamicPropertyIfChanged(root, "flushFrame", flushFrame);
            const int inset = flushFrame ? 0 : 1;
            root->layout()->setContentsMargins(inset, inset, inset, inset);
        }
        if (auto* header = findChild<QWidget*>("windowHeaderBar"))
            setDynamicPropertyIfChanged(header, "flushFrame", flushFrame);
        if (_maximize_btn) {
            _maximize_btn->setIcon(windowMaximizeIcon(maximized));
            _maximize_btn->setToolTip(maximized ? tr("Restore") : tr("Maximize"));
            _maximize_btn->setAccessibleName(maximized ? tr("Restore") : tr("Maximize"));
        }
    }
}

void MainWindow::openSettings() {
    updatePermissionSummary();
    _settings_window->show();
    _settings_window->raise();
    _settings_window->activateWindow();
}

void MainWindow::openActivityLog() {
    _unread_log_events = 0;
    if (_activity_button != nullptr)
        _activity_button->setToolTip(tr("Logs (Ctrl+L)"));
    if (_activity_window != nullptr) {
        _activity_window->show();
        _activity_window->raise();
        _activity_window->activateWindow();
    }
}

void MainWindow::updatePermissionSummary() {
    if (_settings_dialog == nullptr)
        return;
    QString pointerText = tr("Off");
    bool pointerOk = false;
    if (_use_portal && _portal_detector) {
        if (_portal_detector->approvalPending()) {
            pointerText = tr("Waiting for approval");
        } else if (_portal_detector->isActive()) {
            pointerText = tr("Approved");
            pointerOk = true;
        } else if (_edge_auto.blocked) {
            pointerText = tr("Paused");
        } else {
            pointerText = tr("Waiting");
        }
    }
    QString clipboardText = tr("Inactive");
    bool clipboardOk = false;
    if (_use_clipboard_portal && _portal_clipboard) {
        if (_portal_clipboard->approvalPending()) {
            clipboardText = tr("Waiting for approval");
        } else if (_portal_clipboard->requested()) {
            clipboardText = tr("Active");
            clipboardOk = true;
        }
    }
    _settings_dialog->updatePermissionStatus(pointerText, pointerOk, clipboardText, clipboardOk);
}

void MainWindow::sendControlCommand(const QString& command) {
    if (_edge_test_only) {
        _log_view->append(tr("Control request suppressed: edge-test-only mode"));
        return;
    }

    const bool isDeviceCommand = command.trimmed().startsWith("device");
    if (isDeviceCommand && _poll_timer)
        _poll_timer->stop();

    const bool isStatus = command.trimmed().startsWith("status");
    const int timeoutMs = isStatus ? 3000 : 10000;
    _control_client->send(command, static_cast<quint16>(_daemon_manager->controlPort()), timeoutMs,
                          [this, isDeviceCommand](const DaemonControlReply& reply) {
                              const auto& cmd = reply.command;
                              const bool isStatus = cmd.trimmed().startsWith("status");
                              const auto& response = reply.text;
                              const bool valid = reply.transportSucceeded;
                              if (isStatus)
                                  _status_poll_in_flight = false;
                              if (valid) {
                                  handleControlResponse(cmd, response);
                              }
                              if (!valid && isStatus) {
                                  handleDaemonStatusLoss(false);
                              }
                              if (!valid && !isStatus)
                                  _log_view->append(cmd.startsWith("clipboard") ? tr("Clipboard control request failed")
                                                                                : tr("Daemon control request failed"));
                              if (!valid && cmd.trimmed().startsWith("switch") && matchesHandoffCommand(cmd)) {
                                  if (_handoff)
                                      recoverMultiPeerHandoff(tr("Host switch control failed"));
                                  else
                                      pauseAutomaticEdges(tr("Host switch control failed; resume manually"));
                              }
                              if (!valid && cmd.trimmed().startsWith("service-enable")) {
                                  _edge_auto.flowEnableInFlight = false;
                                  pauseAutomaticEdges(tr("Flow enable failed; turn Flow off/on to retry"));
                              }
                              if (isDeviceCommand && _poll_timer && !_poll_timer->isActive())
                                  _poll_timer->start();
                          });
}

void MainWindow::handleControlResponse(const QString& command, const QString& response) {
    const bool isStatus = command.trimmed().startsWith("status");
    if (isStatus) {
        _status_poll_in_flight = false;
        if (auto parsedStatus = parseDaemonStatus(response))
            handleStatusPollUpdate(std::move(*parsedStatus));
        else
            handleDaemonStatusLoss(true);
        return;
    }
    handleControlCommandReply(command, response);
}

void MainWindow::handleStatusPollUpdate(DaemonStatus parsedStatus) {
    const auto oldDaemon = _status_model.status().daemonInstance;
    const bool wasMultiPeer = _status_model.status().multiPeer();
    const auto previousIdentity = _status_model.hasStatus() ? _status_model.peerSessionIdentity() : QString();
    const auto previousPeer = _status_model.primaryPeer();
    const bool hadReadyPeer =
        _status_model.hasStatus() && _status_model.status().ready && _status_model.status().paired;
    const bool wasOperational = hadReadyPeer && _status_model.status().connected &&
                                _status_model.status().flowEnabled && _status_model.status().peerEnabled;
    const auto previousMouse = _status_model.status().localMouse;
    const auto events = _status_model.accept(std::move(parsedStatus));
    const auto& status = _status_model.status();
    const bool legacySingleton = !status.multiPeer() && status.protocolVersion < 2 && status.peers.size() <= 1;

    _clipboard_controller->setMultiPeerMode(status.protocolVersion >= 2 || status.peers.size() > 1);
    if (status.multiPeer())
        syncPeerPlacements();
    if (!_edge_test_only && previousMouse != status.localMouse) {
        const auto mouse = status.localMouse;
        qInfo().noquote() << "Automatic mouse observation:" << QDateTime::currentDateTime().toString("HH:mm:ss.zzz")
                          << (mouse == true    ? "local"
                              : mouse == false ? "remote"
                                               : "unavailable");
    }
    if (!status.multiPeer() && previousPeer.hasIdentity() && previousIdentity != _status_model.peerSessionIdentity() &&
        (hadReadyPeer || _edge_auto.away || _edge_auto.returning ||
         !previousPeer.sameIdentity(_status_model.primaryPeer())) &&
        (hadReadyPeer || _portal_detector->isActive() || _edge_auto.away))
        pauseAutomaticEdges(tr("Flow peer/session changed; resume automatic edges manually"));
    if (!status.multiPeer() && wasOperational && _pending_enabled_state != true &&
        (!status.connected || !status.ready || !status.paired || !status.peerEnabled))
        pauseAutomaticEdges(tr("Flow no longer ready; automatic edges paused"));
    if (legacySingleton && status.flow.move) {
        _peer_placement_direction =
            status.flow.move->direction == EdgeDetector::Reverse ? EdgeDetector::Forward : EdgeDetector::Reverse;
    }
    if (legacySingleton && !wasMultiPeer && events.move)
        positionCursorFromPeerFlow(static_cast<int>(events.move->direction), events.move->position);
    if (legacySingleton && !wasMultiPeer && events.acknowledgement && _edge_auto.waitingForSwitchAck) {
        _edge_auto.waitingForSwitchAck = false;
        _log_view->append(
            QString("[%1] Flow switch acknowledged by peer").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
    }

    if (status.multiPeer()) {
        processMultiPeerStatusEvents(status, events, wasMultiPeer, oldDaemon);
    } else if (wasMultiPeer) {
        _handoff.reset();
        _clipboard_peer_id.clear();
        pauseAutomaticEdges(tr("Multi-peer support lost; resume manually"));
    }

    updateStatusDisplay();
    emit statusUpdated(status, _status_model.topology());
    _daemon_connected = true;
    updateAutomaticEdges();
    _status_label->hide();
    updateDaemonStatusDisplay();
    syncClipboardTargetFromStatus(status, legacySingleton);
}

void MainWindow::processMultiPeerStatusEvents(const DaemonStatus& status, const StatusEvents& events, bool wasMultiPeer,
                                              const QString& oldDaemon) {
    if ((wasMultiPeer && oldDaemon != status.daemonInstance) ||
        (_handoff && (!status.findPeer(_handoff->peerId) || !status.findPeer(_handoff->peerId)->switchable() ||
                      status.findPeer(_handoff->peerId)->connection != _handoff->connection ||
                      _handoff->layout != _peer_placements.generation()))) {
        recoverMultiPeerHandoff(tr("Handoff peer/session/layout changed"));
    }

    const auto returnHandoff = _handoff;
    const auto returnPeerId = returnHandoff ? returnHandoff->peerId : status.handoffPeerId;
    const auto returnConnection = returnHandoff ? returnHandoff->connection : status.handoffConnection;
    const bool ambiguousReturns = returnPeerId.isEmpty() && std::ranges::count_if(events.peers, [](const auto& event) {
                                                                return event.move.has_value();
                                                            }) > 1;
    for (const auto& event : events.peers) {
        if (event.acknowledgement && _edge_auto.waitingForSwitchAck && _handoff && event.peerId == _handoff->peerId &&
            event.connection == _handoff->connection && event.ackRequestId == _handoff->request &&
            _handoff->daemonInstance == status.daemonInstance && _handoff->layout == _peer_placements.generation()) {
            _edge_auto.waitingForSwitchAck = false;
            _handoff_limit.stop();
            _log_view->append(tr("Host switch acknowledged by its destination"));
        }
        if (event.move) {
            if (ambiguousReturns ||
                (!returnPeerId.isEmpty() && (event.peerId != returnPeerId || event.connection != returnConnection)))
                continue;
            const auto* source = status.findPeer(event.peerId);
            if (!source || !source->connected || !source->paired || !source->ready)
                continue;
            const auto side = _peer_placements.side(event.peerId);
            if (!side)
                continue;
            positionCursorFromPeerFlow(static_cast<int>(event.move->direction), event.move->position, side);
            _edge_auto.waitingForSwitchAck = false;
            _handoff_limit.stop();
            _handoff.reset();
        }
    }
}

void MainWindow::syncClipboardTargetFromStatus(const DaemonStatus& status, bool legacySingleton) {
    if (legacySingleton) {
        ClipboardPeerStatus clipboardStatus;
        clipboardStatus.flowConnected = status.connected;
        clipboardStatus.peerIdentity = _status_model.peerSessionIdentity();
        clipboardStatus.pendingId = status.clipboard.pending ? status.clipboard.id : QString();
        _clipboard_controller->observeStatus(clipboardStatus);
        return;
    }
    if (!status.multiPeer()) {
        _clipboard_controller->clearTarget();
        return;
    }

    if (!_handoff && !status.handoffPeerId.isEmpty()) {
        _clipboard_peer_id = status.handoffPeerId;
        _clipboard_connection = status.handoffConnection;
        _clipboard_daemon = status.daemonInstance;
    }
    const auto* target = status.findPeer(_clipboard_peer_id);
    if (target && target->switchable() && target->connection == _clipboard_connection &&
        status.daemonInstance == _clipboard_daemon && status.flowEnabled) {
        _clipboard_controller->setTarget({
            .flowConnected = true,
            .peerIdentity = status.daemonInstance + '\n' + target->id + '\n' + target->connection,
            .pendingId =
                (!_handoff || _handoff->switchSent) && target->clipboard.pending ? target->clipboard.id : QString(),
            .peerId = target->id,
            .connection = target->connection,
        });
    } else {
        _clipboard_controller->clearTarget();
    }
}

void MainWindow::handleControlCommandReply(const QString& command, const QString& response) {
    const QString trimmed = command.trimmed();
    if ((trimmed.startsWith("service-enable") || trimmed.startsWith("service-disable")) &&
        response.startsWith("error")) {
        _edge_auto.flowEnableInFlight = false;
        pauseAutomaticEdges(tr("Flow control failed; turn Flow off/on to retry"));
        _pending_enabled_state.reset();
        if (_flow_toggle_btn != nullptr) {
            _flow_toggle_btn->setEnabled(true);
            _flow_toggle_btn->blockSignals(true);
            _flow_toggle_btn->setChecked(_status_model.status().flowEnabled);
            _flow_toggle_btn->blockSignals(false);
        }
    }

    if (trimmed == "service-enable" && _edge_auto.flowEnableInFlight && response.startsWith("ok")) {
        _handoff.reset();
        _handoff_limit.stop();
        _edge_auto.onFlowEnableSucceeded();
        _auto_resume_timer.start();
    }

    if (trimmed.startsWith("switch") && response.startsWith("error") && matchesHandoffCommand(command)) {
        if (_handoff)
            recoverMultiPeerHandoff(tr("Host switch rejected"));
        else {
            _edge_auto.waitingForSwitchAck = false;
            pauseAutomaticEdges(tr("Host switch rejected; resume automatic edges manually"));
        }
    }
    if (trimmed.startsWith("unpair ") && response.startsWith("ok peer removed")) {
        _log_view->append(tr("Computer removal completed; remote application is not confirmed."));
        return;
    }
    if (trimmed.startsWith("peer-place ") && response.startsWith("ok"))
        onPollStatus();

    if (trimmed.startsWith("clipboard"))
        _log_view->append(tr("Clipboard control request completed"));
    else
        _log_view->append(
            QString("[%1] Daemon: %2").arg(QDateTime::currentDateTime().toString("HH:mm:ss")).arg(response));
}

void MainWindow::handleDaemonStatusLoss(bool invalidResponse) {
    const auto reason = invalidResponse ? tr("Invalid local service status") : tr("Local service connection lost");
    if (!invalidResponse && _status_model.status().multiPeer() && _portal_detector->isActive() && !_edge_auto.blocked) {
        recoverMultiPeerHandoff(reason);
    } else {
        pauseAutomaticEdges(reason);
    }
    _daemon_connected = false;
    _status_poll_in_flight = false;
    _edge_auto.flowEnableInFlight = false;
    _edge_auto.waitingForSwitchAck = false;
    _handoff.reset();
    _handoff_limit.stop();
    _clipboard_peer_id.clear();
    _pending_enabled_state.reset();
    _status_model.connectionLost();
    updateEdgeControlVisibility();
    _clipboard_controller->connectionLost();
    updateStatusDisplay();
    emit statusUpdated(_status_model.status(), _status_model.topology());
    _status_label->setText(invalidResponse ? tr("Local service error") : tr("Local service unavailable"));
    _status_label->setToolTip(tr("Peer status is unknown until a valid local service status is received."));
    _status_label->setStyleSheet(
        "background: #352121; border: 1px solid #4d2d2d; border-radius: 16px; "
        "padding: 8px 14px; color: #ffb7b7; font-weight: 700;");
    _status_label->show();
    updateDaemonStatusDisplay();
}

void MainWindow::onPollStatus() {
    if (_status_poll_in_flight)
        return;
    if (_edge_detector)
        _edge_detector->updateScreenGeometry();
    _status_poll_in_flight = true;
    sendControlCommand("status\n");
}

void MainWindow::onAdvertise() {
    if (_status_model.status().multiPeer()) {
        addComputer();
        return;
    }

    const QString command = QStringLiteral("advertise ms 30000\n");
    sendControlCommand(command);
    _log_view->append(
        QString("[%1] Sent: %2").arg(QDateTime::currentDateTime().toString("HH:mm:ss"), command.trimmed()));
}

void MainWindow::onScan() {
    sendControlCommand("scan\n");
    _log_view->append(QString("[%1] Sent: scan").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
}

void MainWindow::onUnpair() {
    if (_status_model.status().multiPeer()) {
        _log_view->append(tr("Choose the specific computer's context menu to remove it from Flow"));
        return;
    }
    if (_status_model.status().protocolVersion >= 2 || _status_model.status().peers.size() > 1)
        return;
    pauseAutomaticEdges(tr("Unpairing; screen edges paused"));
    sendControlCommand("unpair\n");
    _log_view->append(QString("[%1] Sent: unpair").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
}

void MainWindow::onEnable() {
    _edge_auto.flowEnableInFlight = true;
    _pending_enabled_state = true;
    if (_flow_toggle_btn != nullptr)
        _flow_toggle_btn->setEnabled(false);
    sendControlCommand("service-enable\n");
    _log_view->append(QString("[%1] Sent: service-enable").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
}

void MainWindow::onDisable() {
    _edge_auto.flowEnableInFlight = false;
    _pending_enabled_state = false;
    _handoff.reset();
    _edge_auto.waitingForSwitchAck = false;
    _handoff_limit.stop();
    if (_status_model.status().multiPeer()) {
        _clipboard_peer_id.clear();
        _clipboard_controller->clearTarget();
    }
    suspendAutomaticEdgesForFlowOff();
    updateClipboardStartup();
    if (_flow_toggle_btn != nullptr)
        _flow_toggle_btn->setEnabled(false);
    sendControlCommand("service-disable\n");
    _log_view->append(QString("[%1] Sent: service-disable").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
}

void MainWindow::onPeerEnable() {
    if (_status_model.status().multiPeer()) {
        _log_view->append(tr("Choose the specific computer's context menu to enable it"));
        return;
    }
    if (_status_model.status().protocolVersion >= 2 || _status_model.status().peers.size() > 1)
        return;
    sendControlCommand("peer-enable\n");
    _log_view->append(QString("[%1] Sent: peer-enable").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
}

void MainWindow::onPeerDisable() {
    if (_status_model.status().multiPeer()) {
        _log_view->append(tr("Choose the specific computer's context menu to disable it"));
        return;
    }
    if (_status_model.status().protocolVersion >= 2 || _status_model.status().peers.size() > 1)
        return;
    pauseAutomaticEdges(tr("Peer paused; portal edges disarmed"));
    sendControlCommand("peer-disable\n");
    _log_view->append(QString("[%1] Sent: peer-disable").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
}

void MainWindow::peerCommand(const QString& command, const QString& peerId) {
    const auto& status = _status_model.status();
    const auto request = targetedPeerCommand(status, command, peerId);
    if (!request) {
        _log_view->append(tr("This computer operation is unavailable; pairing was not forgotten"));
        return;
    }
    if (_handoff && _handoff->peerId == peerId && command != "peer-enable") {
        _edge_auto.waitingForSwitchAck = false;
        _handoff.reset();
        _handoff_limit.stop();
        _clipboard_peer_id.clear();
        _clipboard_controller->clearTarget();
        pauseAutomaticEdges(tr("Handoff destination changed; resume manually"));
    }
    sendControlCommand(*request);
}

void MainWindow::addComputer() {
    if (_edge_test_only || !_status_model.status().daemonAvailable || _status_model.status().peers.size() >= 2 ||
        _status_model.status().advertising)
        return;
    const auto daemon = _status_model.status().daemonInstance;
    const auto address =
        runAddComputerDialog(this, _control_client, static_cast<quint16>(_daemon_manager->controlPort()), daemon,
                             [this] { return _status_model.status().daemonInstance; });
    if (address && _status_model.status().daemonInstance == daemon && _status_model.status().peers.size() < 2)
        sendControlCommand(QStringLiteral("advertise add peer=%1 ms=30000\n").arg(*address));
}

void MainWindow::populateInputDeviceCombo() {
    if (_settings_dialog == nullptr || _edge_detector == nullptr)
        return;
    _settings_dialog->populateInputDevices(_edge_detector->deviceCandidates(), _selected_input_device_path);
}

void MainWindow::onInputDeviceChanged(int index) {
    if (_input_device_combo == nullptr || _edge_detector == nullptr || index < 0)
        return;
    const QString path = _input_device_combo->itemData(index).toString();
    _selected_input_device_path = path;
    _edge_detector->stop();
    _edge_detector->setPreferredDevice(path);
    if (!_use_portal && _edge_detector->start()) {
        _log_view->append(QString("[%1] Mouse → %2")
                              .arg(QDateTime::currentDateTime().toString("HH:mm:ss"))
                              .arg(index == 0 ? QStringLiteral("Auto (probe)") : path));
        _edge_label->setText(tr("Edge detect: active"));
    } else if (!_use_portal) {
        _log_view->append(
            QString("[%1] Edge detection unavailable").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
        _edge_label->setText(tr("Edge detect: unavailable"));
    }
    populateInputDeviceCombo();

    if (path.isEmpty() || _edge_test_only)
        return;

    QString hidrawPath;
    for (const auto& c : _edge_detector->deviceCandidates()) {
        if (c.path == path) {
            hidrawPath = c.hidrawPath;
            break;
        }
    }
    if (hidrawPath.isEmpty()) {
        _log_view->append(QStringLiteral("Selected input device has no HID raw device; Flow mouse was not changed"));
        return;
    }
    _daemon_manager->addDevice(QStringLiteral("mouse"), hidrawPath);
}

void MainWindow::refreshHidDevices() {
    if (_edge_test_only)
        return;
    if (_daemon_manager) {
        _daemon_manager->enumerateHidDevices();
        _daemon_manager->queryConfiguredDevices();
    }
}

void MainWindow::populateFlowDeviceCombos() {
    if (_settings_dialog != nullptr)
        _settings_dialog->populateFlowKeyboards(_hid_devices, _configured_keyboard_device_path);
}

void MainWindow::onFlowKeyboardChanged(int index) {
    if (_edge_test_only)
        return;
    if (_flow_keyboard_combo == nullptr)
        return;
    if (!_flow_keyboard_combo_ready)
        return;

    const QString path = _flow_keyboard_combo->itemData(index).toString();
    if (path.isEmpty()) {
        _daemon_manager->removeDevice(QStringLiteral("keyboard"));
    } else {
        _daemon_manager->addDevice(QStringLiteral("keyboard"), path);
    }
}

void MainWindow::onDaemonReachable(bool reachable) {
    updateDaemonStatusDisplay();
    if (reachable) {
        refreshHidDevices();
    }
}

void MainWindow::onDaemonStarted() {
    _log_view->append(QString("[%1] Daemon started").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
    updateDaemonStatusDisplay();
    QTimer::singleShot(1500, this, [this]() { refreshHidDevices(); });
}

void MainWindow::onDaemonStopped() {
    _log_view->append(QString("[%1] Daemon stopped").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
    handleDaemonStatusLoss(false);
    if (_restart_managed_daemon_after_mouse_change) {
        _restart_managed_daemon_after_mouse_change = false;
        QTimer::singleShot(150, this, [this]() { _daemon_manager->ensureDaemonRunning(); });
    }
}

void MainWindow::onDaemonError(const QString& message) {
    _log_view->append(
        QString("[%1] Daemon error: %2").arg(QDateTime::currentDateTime().toString("HH:mm:ss")).arg(message));
    updateDaemonStatusDisplay();
}

void MainWindow::onHidDevicesEnumerated(const QVector<DaemonManager::HidDevice>& devices) {
    _hid_devices = devices;
    _flow_keyboard_combo_ready = false;
    populateFlowDeviceCombos();
    _flow_keyboard_combo_ready = true;

    const auto logiCount = std::ranges::count_if(devices, &DaemonManager::HidDevice::isLogitech);
    _log_view->append(QString("[%1] Found %2 HID device(s), %3 Logitech")
                          .arg(QDateTime::currentDateTime().toString("HH:mm:ss"))
                          .arg(devices.size())
                          .arg(logiCount));
}

void MainWindow::onConfiguredDevicesEnumerated(const QString& flowMousePath, const QString& keyboardPath) {
    _configured_flow_device_path = flowMousePath;
    _configured_keyboard_device_path = keyboardPath;
    if (_input_device_combo != nullptr)
        _input_device_combo->setToolTip(flowMousePath.isEmpty()
                                            ? tr("Flow mouse: not configured in logi-flow-cli")
                                            : tr("Flow mouse configured by logi-flow-cli: %1").arg(flowMousePath));

    _flow_keyboard_combo_ready = false;
    populateFlowDeviceCombos();
    _flow_keyboard_combo_ready = true;
}

void MainWindow::onDeviceCommandFinished(const QString& action, const QString& kind, const QString& path, bool success,
                                         const QString& output) {
    const QString detail = output.isEmpty() ? (success ? tr("saved") : tr("command failed")) : output;
    if (!success) {
        _log_view->append(QString("[%1] Device configuration failed: %2")
                              .arg(QDateTime::currentDateTime().toString("HH:mm:ss"), detail));
        _daemon_manager->queryConfiguredDevices();
        return;
    }

    _log_view->append(
        QString("[%1] Device configuration: %2").arg(QDateTime::currentDateTime().toString("HH:mm:ss"), detail));
    _daemon_manager->queryConfiguredDevices();

    if (kind != QStringLiteral("mouse") || action != QStringLiteral("add"))
        return;

    if (_daemon_manager->ownsDaemon()) {
        _restart_managed_daemon_after_mouse_change = true;
        _daemon_manager->stopDaemon();
        _log_view->append(QString("[%1] Restarting managed daemon after mouse configuration: %2")
                              .arg(QDateTime::currentDateTime().toString("HH:mm:ss"), path));
    } else if (_daemon_connected) {
        _log_view->append(QString("[%1] Mouse saved by the CLI; restart the external daemon to apply it")
                              .arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
    } else {
        _daemon_manager->ensureDaemonRunning();
    }
}

void MainWindow::updateDaemonStatusDisplay() {
    if (_settings_dialog != nullptr)
        _settings_dialog->updateDaemonStatus(_daemon_manager && _daemon_manager->ownsDaemon(), _daemon_connected);
}

}
