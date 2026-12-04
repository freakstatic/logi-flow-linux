#include "logi/flow/ui/DaemonManager.hpp"
#include "logi/flow/ui/EdgeDetector.hpp"
#include "logi/flow/ui/FlowWidgets.hpp"
#include "logi/flow/ui/MainWindow.hpp"
#include "logi/flow/ui/PeerPlacement.hpp"
#include "logi/flow/ui/PortalClipboard.hpp"
#include "logi/flow/ui/PortalEdgeDetector.hpp"
#include "logi/flow/ui/SettingsDialog.hpp"
#include "logi/flow/ui/TopologyCanvas.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QFrame>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QLabel>
#include <QMap>
#include <QMenu>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QStatusBar>
#include <QStringList>
#include <QTextEdit>
#include <QVBoxLayout>

#include <optional>

namespace logi::flow::ui {

namespace {

std::optional<int> placementSideFromDropPoint(const QPoint& dropPos, const QWidget* reference) {
    if (reference == nullptr)
        return std::nullopt;
    const QPoint center = reference->mapToGlobal(reference->rect().center());
    return placementSideFromPoint(dropPos, center);
}

}  // namespace

void MainWindow::setupUi() {
    setWindowTitle(tr("Logi Flow"));
    setMinimumSize(820, 620);
    resize(1040, 900);

    auto* central = new QWidget(this);
    central->setObjectName("root");
    setCentralWidget(central);
    auto* mainLayout = new QVBoxLayout(central);
    mainLayout->setContentsMargins(20, 20, 20, 12);
    mainLayout->setSpacing(18);

    mainLayout->addLayout(buildTopBar());

    auto* scroll = new QScrollArea;
    scroll->setObjectName("contentScroll");
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* content = new QWidget;
    content->setObjectName("scrollContent");
    auto* contentColumn = new QVBoxLayout(content);
    contentColumn->setContentsMargins(0, 0, 6, 0);
    contentColumn->setSpacing(14);
    scroll->setWidget(content);

    contentColumn->addWidget(buildSummaryBand());
    setupSettingsDialog();
    setupTopologyCanvas();
    contentColumn->addWidget(_topology_canvas);
    contentColumn->addWidget(buildActivityLogPanel(), 1);

    mainLayout->addWidget(scroll, 1);

    central->setStyleSheet(mainWindowStyleSheet());
    _settings_window->setStyleSheet(central->styleSheet());
    for (auto* button : findChildren<QPushButton*>())
        button->setCursor(Qt::PointingHandCursor);
    for (auto* toggle : findChildren<QCheckBox*>())
        toggle->setCursor(Qt::PointingHandCursor);

    statusBar()->setStyleSheet("QStatusBar { background: #12171b; color: #b1bec6; font-size: 12px; }");
    statusBar()->showMessage(tr("Polling daemon on 127.0.0.1:%1...").arg(_daemon_manager->controlPort()));
}

QHBoxLayout* MainWindow::buildTopBar() {
    auto* topBar = new QHBoxLayout;
    topBar->setSpacing(16);
    auto* titleColumn = new QVBoxLayout;
    titleColumn->setSpacing(2);
    _title_label = new QLabel(tr("Logi Flow"));
    _title_label->setObjectName("pageTitle");
    _subtitle_label = new QLabel(tr("Your computers, connected."));
    _subtitle_label->setObjectName("pageSubtitle");
    titleColumn->addWidget(_title_label);
    titleColumn->addWidget(_subtitle_label);
    topBar->addLayout(titleColumn);
    topBar->addStretch();

    _status_label = new QLabel(tr("Connecting to local service…"));
    _status_label->setObjectName("statusPill");
    _status_label->setTextFormat(Qt::PlainText);
    topBar->addWidget(_status_label, 0, Qt::AlignVCenter);

    _flow_toggle_btn = new ToggleSwitch(tr("Flow"));
    _flow_toggle_btn->setObjectName("flowToggle");
    _flow_toggle_btn->setToolTip(
        tr("Enable Flow and automatic screen-edge switching. "
           "Portal edges require desktop approval. Use Resume screen edges if detection pauses."));
    connect(_flow_toggle_btn, &QCheckBox::clicked, this, [this](bool checked) {
        if (checked)
            onEnable();
        else
            onDisable();
    });
    topBar->addWidget(_flow_toggle_btn, 0, Qt::AlignVCenter);

    _settings_button = new QPushButton;
    _settings_button->setObjectName("settingsButton");
    _settings_button->setIcon(settingsIcon());
    _settings_button->setIconSize(QSize(22, 22));
    _settings_button->setFixedSize(42, 42);
    _settings_button->setAccessibleName(tr("Settings"));
    _settings_button->setToolTip(tr("Settings (Ctrl+,)"));
    _settings_button->setShortcut(QKeySequence(QStringLiteral("Ctrl+,"), QKeySequence::PortableText));
    connect(_settings_button, &QPushButton::clicked, this, &MainWindow::openSettings);
    topBar->addWidget(_settings_button, 0, Qt::AlignVCenter);
    return topBar;
}

QFrame* MainWindow::buildSummaryBand() {
    auto* summaryBand = new QFrame;
    summaryBand->setObjectName("summaryBand");
    auto* summaryLayout = new QGridLayout(summaryBand);
    summaryLayout->setContentsMargins(20, 18, 20, 18);
    summaryLayout->setHorizontalSpacing(18);
    summaryLayout->setVerticalSpacing(10);

    _connected_label = new QLabel(tr("Flow state"));
    _connected_label->setObjectName("connectionTitle");
    _connected_label->setTextFormat(Qt::PlainText);
    _connected_label->setWordWrap(true);
    summaryLayout->addWidget(_connected_label, 0, 0);
    _flow_channel_label = new QLabel(tr("Channel"));
    _flow_channel_label->setObjectName("channelPill");
    summaryLayout->addWidget(_flow_channel_label, 0, 1, Qt::AlignRight | Qt::AlignTop);

    _advertising_label = new QLabel(tr("Advertising"));
    _advertising_label->setObjectName("metricMeta");
    _enabled_label = new QLabel(tr("Flow enabled"));
    _enabled_label->setObjectName("metricMeta");
    _enabled_label->setWordWrap(true);
    summaryLayout->addWidget(_enabled_label, 1, 0, 1, 2);
    _session_frames_label = new QLabel(tr("Frames"));
    _session_frames_label->setObjectName("metricMeta");
    auto* edgeCaption = new QLabel(tr("SCREEN EDGES"));
    edgeCaption->setObjectName("eyebrow");
    summaryLayout->addWidget(edgeCaption, 2, 0, 1, 2);
    _edge_label = new QLabel(tr("Edge detection"));
    _edge_label->setObjectName("edgeStatus");
    _edge_label->setTextFormat(Qt::PlainText);
    _edge_label->setWordWrap(true);
    summaryLayout->addWidget(_edge_label, 3, 0, 1, 2);
    _retry_edges_button = new QPushButton(tr("Resume screen edges"));
    _retry_edges_button->setObjectName("resumeScreenEdges");
    _retry_edges_button->hide();
    summaryLayout->addWidget(_retry_edges_button, 3, 2, Qt::AlignRight);
    connect(_retry_edges_button, &QPushButton::clicked, this, &MainWindow::retryAutomaticEdges);
    _clipboard_label = new QLabel(tr("Clipboard"));
    _clipboard_label->setObjectName("metricMeta");
    summaryLayout->addWidget(_clipboard_label, 4, 0);
    summaryLayout->addWidget(_advertising_label, 4, 1, Qt::AlignRight);
    _clipboard_label->setWordWrap(true);
    _clipboard_label->setTextFormat(Qt::PlainText);
    summaryLayout->setColumnStretch(0, 1);
    return summaryBand;
}

void MainWindow::setupSettingsDialog() {
    const bool wayland = QGuiApplication::platformName().startsWith("wayland") ||
                         qEnvironmentVariable("XDG_SESSION_TYPE").compare("wayland", Qt::CaseInsensitive) == 0;
    _settings_dialog = new SettingsDialog(this, _edge_test_only, _use_clipboard_portal, wayland);
    _settings_window = _settings_dialog;
    _edge_backend_combo = _settings_dialog->edgeBackendCombo();
    _portal_arm_button = _settings_dialog->portalArmButton();
    _continuous_edge_test = _settings_dialog->continuousEdgeTest();
    _input_device_combo = _settings_dialog->inputDeviceCombo();
    _flow_keyboard_combo = _settings_dialog->flowKeyboardCombo();
    _refresh_devices_btn = _settings_dialog->refreshDevicesButton();
    _clipboard_startup_check = _settings_dialog->clipboardStartupCheck();
    _clipboard_portal_button = _settings_dialog->clipboardPortalButton();
    _daemon_status_label = _settings_dialog->daemonStatusLabel();
    _daemon_toggle_btn = _settings_dialog->daemonToggleButton();

    connect(_clipboard_portal_button, &QPushButton::clicked, this, [this] {
        if (!_use_clipboard_portal || _edge_test_only || _portal_detector->approvalPending())
            return;
        _clipboard_startup.manualAction();
        if (_portal_clipboard->requested())
            _portal_clipboard->stop();
        else
            _portal_clipboard->start();
    });
    connect(_edge_backend_combo, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this] { configureEdgeBackend(); });
    connect(_portal_arm_button, &QPushButton::clicked, this, [this] {
        if (!_edge_test_only)
            return;  // Normal mode has only the main Flow toggle.
        if (_edge_test_only && _continuous_edge_test->isChecked()) {
            if (_portal_detector->isActive())
                _portal_detector->cancel();
            else {
                _test_edges = 0;
                _test_return_guard = false;
                _test_guard_seen = false;
                _portal_detector->start(resolvedPeerPlacementSide().value_or(EdgeDetector::Right), true);
            }
            return;
        }
        if (_portal_detector->isActive())
            _portal_detector->cancel();
        else
            _portal_detector->start(resolvedPeerPlacementSide().value_or(EdgeDetector::Right));
    });
    connect(_continuous_edge_test, &QCheckBox::clicked, this, [this] {
        _test_resume_timer.stop();
        _portal_detector->cancel(tr("Portal test mode changed; press Arm when ready"));
    });
    connect(_input_device_combo, qOverload<int>(&QComboBox::currentIndexChanged), this,
            &MainWindow::onInputDeviceChanged);
    connect(_flow_keyboard_combo, qOverload<int>(&QComboBox::currentIndexChanged), this,
            &MainWindow::onFlowKeyboardChanged);
    connect(_refresh_devices_btn, &QPushButton::clicked, this, [this]() {
        refreshHidDevices();
        _log_view->append(
            QString("[%1] Rescanning HID devices...").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
    });
    connect(_clipboard_startup_check, &QCheckBox::toggled, this, [this](bool checked) {
        if (_edge_test_only)
            return;
        QSettings().setValue("clipboard/setupAtStartup", checked);
        updateAutomaticEdges();
    });
    connect(_daemon_toggle_btn, &QPushButton::clicked, this, [this]() {
        if (_edge_test_only)
            return;
        if (_daemon_manager->ownsDaemon()) {
            _daemon_manager->stopDaemon();
        } else {
            _daemon_manager->ensureDaemonRunning();
        }
    });
}

void MainWindow::setupTopologyCanvas() {
    _topology_canvas = new TopologyCanvas;
    _placement_label = _topology_canvas->placementLabel();
    _peer_card_frame = _topology_canvas->primaryPeerCard().frame;
    _peer_card_title_label = _topology_canvas->primaryPeerCard().title;
    _peer_card_detail_label = _topology_canvas->primaryPeerCard().detail;
    _peer_card_state_label = _topology_canvas->primaryPeerCard().state;
    _secondary_peer_card_frame = _topology_canvas->secondaryPeerCard().frame;
    _secondary_peer_card_title_label = _topology_canvas->secondaryPeerCard().title;
    _secondary_peer_card_detail_label = _topology_canvas->secondaryPeerCard().detail;
    _secondary_peer_card_state_label = _topology_canvas->secondaryPeerCard().state;
    _local_card_frame = _topology_canvas->localCard().frame;
    _local_card_title_label = _topology_canvas->localCard().title;
    _local_card_detail_label = _topology_canvas->localCard().detail;
    _local_card_state_label = _topology_canvas->localCard().state;
    _peer_cards_container = _topology_canvas->peerCardsContainer();
    _peer_cards_layout = _topology_canvas->peerCardsLayout();
    _connection_widget = _topology_canvas->connectionWidget();
    _topology_cluster_layout = _topology_canvas->topologyClusterLayout();
    _multi_peer_layout = _topology_canvas->multiPeerLayout();
    _connection_bridge_layout = _topology_canvas->connectionBridgeLayout();
    _connection_line_left = _topology_canvas->connectionLineLeft();
    _connection_line_right = _topology_canvas->connectionLineRight();
    _advertise_btn = _topology_canvas->advertiseButton();
    _unpair_btn = _topology_canvas->unpairButton();
    connect(_advertise_btn, &QPushButton::clicked, this, &MainWindow::onAdvertise);
    connect(_unpair_btn, &QPushButton::clicked, this, &MainWindow::onUnpair);

    for (auto* frame : {_peer_card_frame, _secondary_peer_card_frame})
        bindPeerCardInteractions(frame);
}

void MainWindow::bindPeerCardInteractions(QFrame* frame) {
    auto* draggablePeerCard = static_cast<DraggableHostCard*>(frame);
    connect(
        draggablePeerCard, &QWidget::customContextMenuRequested, this, [this, draggablePeerCard](const QPoint& pos) {
            const auto id = draggablePeerCard->property("peerId").toString();
            const auto* peer = _status_model.status().findPeer(id);
            const auto connection = peer ? peer->connection : QString();
            QMenu menu(this);
            const bool enabled = peer ? peer->enabled : _status_model.status().peerEnabled;
            QAction* togglePeerAction = menu.addAction(enabled ? tr("Disable peer") : tr("Enable peer"));
            togglePeerAction->setEnabled(_status_model.status().daemonAvailable &&
                                         (_status_model.status().multiPeer()
                                              ? peer != nullptr
                                              : draggablePeerCard == _peer_card_frame &&
                                                    _status_model.status().protocolVersion < 2 &&
                                                    _status_model.status().peers.size() <= 1));
            auto* placementMenu = menu.addMenu(tr("Switching edge"));
            placementMenu->setEnabled(_status_model.status().multiPeer() ? peer != nullptr
                                                                         : draggablePeerCard == _peer_card_frame);
            QMap<QAction*, int> placements;
            const QStringList names{tr("Left"), tr("Right"), tr("Top"), tr("Bottom")};
            for (int side = 0; side < 4; ++side)
                placements.insert(placementMenu->addAction(names[side]), side);
            auto* unassigned = placementMenu->addAction(tr("Unassigned"));
            auto* remove = menu.addAction(tr("Remove this computer from Flow"));
            remove->setEnabled(peer && peer->paired && _status_model.status().daemonAvailable &&
                               !_status_model.status().removalPending && (!peer->connected || !connection.isEmpty()));
            remove->setToolTip(
                tr("Remove this computer using native Flow Settings. "
                   "An offline computer may retain its old settings; remote application is not confirmed."));
            QAction* chosen = menu.exec(draggablePeerCard->mapToGlobal(pos));
            if (chosen == togglePeerAction) {
                const auto* current = _status_model.status().findPeer(id);
                const bool currentEnabled = current ? current->enabled : _status_model.status().peerEnabled;
                if (_status_model.status().multiPeer()) {
                    if (current)
                        peerCommand(currentEnabled ? "peer-disable" : "peer-enable", id);
                } else if (draggablePeerCard == _peer_card_frame) {
                    currentEnabled ? onPeerDisable() : onPeerEnable();
                }
            } else if (placements.contains(chosen) || chosen == unassigned) {
                const auto side = chosen == unassigned ? std::optional<int>{} : std::optional(placements.value(chosen));
                if (_status_model.status().multiPeer())
                    applyPeerPlacementFor(id, side, true);
                else if (draggablePeerCard == _peer_card_frame)
                    applyPeerPlacement(side, true);
            } else if (chosen == remove) {
                const auto* current = _status_model.status().findPeer(id);
                if (current && current->connection == connection)
                    peerCommand("unpair", id);
            }
        });
    draggablePeerCard->setPressCallback([this, draggablePeerCard](const QPoint& pressPos) {
        if (!_status_model.status().multiPeer())
            return;
        _drag_peer_id = draggablePeerCard->property("peerId").toString();
        _drag_grab_offset = pressPos - draggablePeerCard->mapToGlobal(QPoint());
        _peer_placement_notice.clear();
    });
    draggablePeerCard->setPreviewCallback([this, draggablePeerCard](const QPoint& dropPos) {
        if (_status_model.status().multiPeer()) {
            const auto* peer = _status_model.status().findPeer(_drag_peer_id);
            if (!peer || draggablePeerCard->property("peerId").toString() != _drag_peer_id)
                return;
            _drag_ghost_label = _topology_canvas->showMultiPeerDragGhost(
                centralWidget(), draggablePeerCard, peer->hostName, dropPos, _drag_grab_offset,
                placementSideFromDropPoint(dropPos, _local_card_frame));
        } else if (draggablePeerCard == _peer_card_frame)
            updatePeerDragFeedback(dropPos);
    });
    draggablePeerCard->setDropCallback([this, draggablePeerCard](const QPoint& dropPos) {
        if (_status_model.status().multiPeer()) {
            if (draggablePeerCard->property("peerId").toString() == _drag_peer_id)
                applyPeerPlacementFor(_drag_peer_id, placementSideFromDropPoint(dropPos, _local_card_frame), true);
        } else if (draggablePeerCard == _peer_card_frame)
            applyPeerPlacement(placementSideFromDropPoint(dropPos, _local_card_frame), true);
    });
    draggablePeerCard->setEndCallback([this]() {
        _drag_peer_id.clear();
        _topology_canvas->hideMultiPeerDragGhost();
        if (_status_model.status().multiPeer())
            updateMultiPeerPlacementHint();
        else
            endPeerDragFeedback();
    });
}

QFrame* MainWindow::buildActivityLogPanel() {
    auto* logPanel = new QFrame;
    logPanel->setObjectName("logPanel");
    auto* logLayout = new QVBoxLayout(logPanel);
    logLayout->setContentsMargins(20, 18, 20, 18);
    logLayout->setSpacing(12);
    auto* logHeading = new QHBoxLayout;
    auto* logTitle = new QLabel(tr("Activity"));
    logTitle->setObjectName("sectionTitle");
    logHeading->addWidget(logTitle);
    logHeading->addStretch();
    logHeading->addWidget(_session_frames_label);
    auto* clearLog = new QPushButton(tr("Clear"));
    clearLog->setObjectName("clearActivity");
    clearLog->setToolTip(tr("Clear this view only; saved diagnostic files are not deleted"));
    logHeading->addWidget(clearLog);
    logLayout->addLayout(logHeading);
    _log_view = new QTextEdit;
    _log_view->setReadOnly(true);
    _log_view->setObjectName("logView");
    _log_view->setAccessibleName(tr("Flow activity log"));
    _log_view->setMinimumHeight(130);
    _log_view->document()->setMaximumBlockCount(1000);
    connect(clearLog, &QPushButton::clicked, _log_view, &QTextEdit::clear);
    logLayout->addWidget(_log_view, 1);
    return logPanel;
}

}  // namespace logi::flow::ui
