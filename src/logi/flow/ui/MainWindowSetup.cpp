#include "logi/flow/ui/DaemonManager.hpp"
#include "logi/flow/ui/EdgeDetector.hpp"
#include "logi/flow/ui/FlowWidgets.hpp"
#include "logi/flow/ui/MainWindow.hpp"
#include "logi/flow/ui/PeerPlacement.hpp"
#include "logi/flow/ui/PortalClipboard.hpp"
#include "logi/flow/ui/PortalEdgeDetector.hpp"
#include "logi/flow/ui/SettingsDialog.hpp"
#include "logi/flow/ui/TopologyCanvas.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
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

}

void MainWindow::setupUi() {
    setWindowTitle(tr("Logi Flow"));
    setWindowFlags(windowFlags() | Qt::FramelessWindowHint);
    setAttribute(Qt::WA_TranslucentBackground);
    setMinimumSize(720, 300);
    resize(840, 750);
    new FramelessResizeFilter(this);

    auto* central = new QWidget(this);
    central->setObjectName("root");
    central->setAttribute(Qt::WA_StyledBackground);
    central->setAttribute(Qt::WA_Hover, true);
    setCentralWidget(central);
    auto* mainLayout = new QVBoxLayout(central);
    // Keep the title bar inside the outer outline, including at the top corners.
    mainLayout->setContentsMargins(1, 1, 1, 1);
    mainLayout->setSpacing(0);

    setupSettingsDialog();
    setupTopologyCanvas();
    setupActivityDialog();

    mainLayout->addWidget(buildWindowBar());

    auto* bodyLayout = new QVBoxLayout;
    bodyLayout->setContentsMargins(20, 14, 14, 18);
    bodyLayout->setSpacing(12);
    auto* toolbarLayout = buildTopBar();
    toolbarLayout->setContentsMargins(0, 0, 6, 0);
    bodyLayout->addLayout(toolbarLayout);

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
    contentColumn->addWidget(_topology_canvas, 1);

    bodyLayout->addWidget(scroll, 1);
    mainLayout->addLayout(bodyLayout, 1);

    central->setStyleSheet(mainWindowStyleSheet());
    _settings_window->setStyleSheet(central->styleSheet());
    _activity_window->setStyleSheet(central->styleSheet());
    for (auto* button : findChildren<QPushButton*>())
        button->setCursor(Qt::PointingHandCursor);
    for (auto* toggle : findChildren<QCheckBox*>())
        toggle->setCursor(Qt::PointingHandCursor);
}

QFrame* MainWindow::buildWindowBar() {
    auto* headerBar = new WindowHeaderBar(this);
    auto* barLayout = new QHBoxLayout(headerBar);
    barLayout->setContentsMargins(6, 0, 6, 0);
    barLayout->setSpacing(4);

    barLayout->addSpacing(98);
    barLayout->addStretch(1);

    auto* title = new QLabel(tr("Logi Flow"));
    title->setObjectName("windowBarTitle");
    title->setAlignment(Qt::AlignCenter);
    title->setAttribute(Qt::WA_TransparentForMouseEvents);
    barLayout->addWidget(title, 0, Qt::AlignCenter);
    barLayout->addStretch(1);

    auto* minimizeBtn = new QPushButton;
    minimizeBtn->setObjectName("windowMinButton");
    minimizeBtn->setIcon(windowMinimizeIcon());
    minimizeBtn->setIconSize(QSize(14, 14));
    minimizeBtn->setFixedSize(30, 26);
    minimizeBtn->setAccessibleName(tr("Minimize"));
    minimizeBtn->setToolTip(tr("Minimize"));
    connect(minimizeBtn, &QPushButton::clicked, this, &QWidget::showMinimized);
    barLayout->addWidget(minimizeBtn, 0, Qt::AlignVCenter);

    _maximize_btn = new QPushButton;
    _maximize_btn->setObjectName("windowMaxButton");
    _maximize_btn->setIcon(windowMaximizeIcon(false));
    _maximize_btn->setIconSize(QSize(14, 14));
    _maximize_btn->setFixedSize(30, 26);
    _maximize_btn->setAccessibleName(tr("Maximize"));
    _maximize_btn->setToolTip(tr("Maximize"));
    connect(_maximize_btn, &QPushButton::clicked, this, [this] {
        if (isMaximized())
            showNormal();
        else
            showMaximized();
    });
    barLayout->addWidget(_maximize_btn, 0, Qt::AlignVCenter);

    auto* closeBtn = new QPushButton;
    closeBtn->setObjectName("windowCloseButton");
    closeBtn->setIcon(windowCloseIcon());
    closeBtn->setIconSize(QSize(14, 14));
    closeBtn->setFixedSize(30, 26);
    closeBtn->setAccessibleName(tr("Close"));
    closeBtn->setToolTip(tr("Close"));
    connect(closeBtn, &QPushButton::clicked, this, &QWidget::close);
    barLayout->addWidget(closeBtn, 0, Qt::AlignVCenter);

    return headerBar;
}

QHBoxLayout* MainWindow::buildTopBar() {
    auto* topBar = new QHBoxLayout;
    topBar->setSpacing(10);

    auto* headerActions = new QHBoxLayout;
    headerActions->setContentsMargins(0, 0, 0, 0);
    headerActions->setSpacing(8);
    _topology_canvas->setHeaderActionsLayout(headerActions);
    topBar->addLayout(headerActions);

    _status_label = new QLabel;
    _status_label->setObjectName("statusPill");
    _status_label->setTextFormat(Qt::PlainText);
    _status_label->hide();
    topBar->addWidget(_status_label, 0, Qt::AlignVCenter);

    _retry_edges_button = new QPushButton(tr("Resume screen edges"));
    _retry_edges_button->setObjectName("connectionButton");
    _retry_edges_button->hide();
    connect(_retry_edges_button, &QPushButton::clicked, this, &MainWindow::retryAutomaticEdges);
    topBar->addWidget(_retry_edges_button, 0, Qt::AlignVCenter);

    _placement_label->hide();
    topBar->addWidget(_placement_label, 0, Qt::AlignVCenter);
    topBar->addStretch(1);

    _flow_toggle_btn = new ToggleSwitch(QString());
    _flow_toggle_btn->setObjectName("flowToggle");
    _flow_toggle_btn->setAccessibleName(tr("Enable Flow"));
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

    _activity_button = new QPushButton;
    _activity_button->setObjectName("logButton");
    _activity_button->setIcon(activityLogIcon());
    _activity_button->setIconSize(QSize(19, 19));
    _activity_button->setFixedSize(36, 36);
    _activity_button->setAccessibleName(tr("Logs"));
    _activity_button->setToolTip(tr("Logs (Ctrl+L)"));
    _activity_button->setShortcut(QKeySequence(QStringLiteral("Ctrl+L"), QKeySequence::PortableText));
    connect(_activity_button, &QPushButton::clicked, this, &MainWindow::openActivityLog);
    topBar->addWidget(_activity_button, 0, Qt::AlignVCenter);

    _settings_button = new QPushButton;
    _settings_button->setObjectName("settingsButton");
    _settings_button->setIcon(settingsIcon());
    _settings_button->setIconSize(QSize(19, 19));
    _settings_button->setFixedSize(36, 36);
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
            return;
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

    bindPeerCardInteractions(_peer_card_frame, _topology_canvas->primaryPeerCard().menuButton);
    bindPeerCardInteractions(_secondary_peer_card_frame, _topology_canvas->secondaryPeerCard().menuButton);
}

void MainWindow::showPeerCardMenu(QFrame* frame, const QPoint& globalPos) {
    auto* draggablePeerCard = dynamic_cast<DraggableHostCard*>(frame);
    if (!draggablePeerCard)
        return;
    const auto id = draggablePeerCard->property("peerId").toString();
    const auto* peer = _status_model.status().findPeer(id);
    const auto connection = peer ? peer->connection : QString();
    QMenu menu(this);
    const bool enabled = peer ? peer->enabled : _status_model.status().peerEnabled;
    QAction* togglePeerAction = menu.addAction(enabled ? tr("Disable peer") : tr("Enable peer"));
    togglePeerAction->setEnabled(_status_model.status().daemonAvailable &&
                                 (_status_model.status().multiPeer() ? peer != nullptr
                                                                     : draggablePeerCard == _peer_card_frame &&
                                                                           _status_model.status().protocolVersion < 2 &&
                                                                           _status_model.status().peers.size() <= 1));
    auto* placementMenu = menu.addMenu(tr("Switching edge"));
    placementMenu->setEnabled(_status_model.status().multiPeer() ? peer != nullptr
                                                                 : draggablePeerCard == _peer_card_frame);
    QMap<QAction*, int> placements;
    const QStringList names{tr("← Left"), tr("→ Right"), tr("↑ Top"), tr("↓ Bottom")};
    const auto currentSide =
        _status_model.status().multiPeer() ? _peer_placements.side(id) : resolvedPeerPlacementSide();
    const bool horizontalOnly = peer && peer->horizontalSide.has_value();
    for (int side = 0; side < (horizontalOnly ? 2 : 4); ++side) {
        QAction* action = placementMenu->addAction(names[side]);
        action->setCheckable(true);
        action->setChecked(currentSide.has_value() && *currentSide == side);
        placements.insert(action, side);
    }
    QAction* unassigned = nullptr;
    if (!horizontalOnly) {
        placementMenu->addSeparator();
        unassigned = placementMenu->addAction(tr("Unassigned"));
        unassigned->setCheckable(true);
        unassigned->setChecked(!currentSide.has_value());
    }
    menu.addSeparator();
    auto* remove = menu.addAction(tr("Remove this computer from Flow"));
    remove->setEnabled(peer && peer->paired && _status_model.status().daemonAvailable &&
                       !_status_model.status().removalPending && (!peer->connected || !connection.isEmpty()));
    remove->setToolTip(
        tr("Remove this computer using native Flow Settings. "
           "An offline computer may retain its old settings; remote application is not confirmed."));
    QAction* chosen = menu.exec(globalPos);
    if (chosen == togglePeerAction) {
        const auto* current = _status_model.status().findPeer(id);
        const bool currentEnabled = current ? current->enabled : _status_model.status().peerEnabled;
        if (_status_model.status().multiPeer()) {
            if (current)
                peerCommand(currentEnabled ? "peer-disable" : "peer-enable", id);
        } else if (draggablePeerCard == _peer_card_frame) {
            currentEnabled ? onPeerDisable() : onPeerEnable();
        }
    } else if (placements.contains(chosen) || (unassigned != nullptr && chosen == unassigned)) {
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
}

void MainWindow::bindPeerCardInteractions(QFrame* frame, QPushButton* menuButton) {
    auto* draggablePeerCard = dynamic_cast<DraggableHostCard*>(frame);
    if (!draggablePeerCard)
        return;
    connect(draggablePeerCard, &QWidget::customContextMenuRequested, this,
            [this, draggablePeerCard](const QPoint& pos) {
                showPeerCardMenu(draggablePeerCard, draggablePeerCard->mapToGlobal(pos));
            });
    if (menuButton) {
        connect(menuButton, &QPushButton::clicked, this, [this, draggablePeerCard, menuButton] {
            showPeerCardMenu(draggablePeerCard, menuButton->mapToGlobal(QPoint(0, menuButton->height() + 2)));
        });
    }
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
                centralWidget(), draggablePeerCard, dropPos, _drag_grab_offset,
                placementSideFromDropPoint(dropPos, _local_card_frame), peer->horizontalSide.has_value());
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

void MainWindow::setupActivityDialog() {
    _activity_window = new QDialog(this);
    _activity_window->setObjectName("activityWindow");
    _activity_window->setWindowTitle(tr("Logs"));
    _activity_window->setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    _activity_window->setModal(false);
    _activity_window->setMinimumSize(540, 380);
    _activity_window->resize(700, 500);

    auto* summaryBand = buildSummaryBand();
    summaryBand->setParent(_activity_window);
    summaryBand->hide();

    auto* dialogLayout = new QVBoxLayout(_activity_window);
    dialogLayout->setContentsMargins(18, 16, 18, 16);
    dialogLayout->setSpacing(12);

    _log_view = new QTextEdit;
    _log_view->setReadOnly(true);
    _log_view->setObjectName("logView");
    _log_view->setAccessibleName(tr("Flow logs"));
    _log_view->document()->setMaximumBlockCount(1000);
    dialogLayout->addWidget(_log_view, 1);

    auto* footer = new QHBoxLayout;
    footer->setSpacing(8);
    _clear_log_btn = new QPushButton(tr("Clear"));
    _clear_log_btn->setObjectName("clearActivity");
    _clear_log_btn->setCursor(Qt::PointingHandCursor);
    _clear_log_btn->setToolTip(tr("Clear this view only; saved diagnostic files are not deleted"));
    auto* copyBtn = new QPushButton(tr("Copy"));
    copyBtn->setObjectName("ghostButton");
    copyBtn->setCursor(Qt::PointingHandCursor);
    copyBtn->setToolTip(tr("Copy visible log text"));
    auto* closeBtn = new QPushButton(tr("Close"));
    closeBtn->setObjectName("ghostButton");
    closeBtn->setCursor(Qt::PointingHandCursor);
    closeBtn->setDefault(true);
    footer->addWidget(_clear_log_btn);
    footer->addWidget(copyBtn);
    footer->addStretch();
    footer->addWidget(_session_frames_label, 0, Qt::AlignVCenter);
    footer->addSpacing(8);
    footer->addWidget(closeBtn);
    dialogLayout->addLayout(footer);

    connect(_clear_log_btn, &QPushButton::clicked, this, [this] {
        _log_view->clear();
        _unread_log_events = 0;
        if (_activity_button != nullptr)
            _activity_button->setToolTip(tr("Logs (Ctrl+L)"));
    });
    connect(copyBtn, &QPushButton::clicked, this, [this] {
        if (QClipboard* clipboard = QApplication::clipboard())
            clipboard->setText(_log_view->toPlainText());
    });
    connect(closeBtn, &QPushButton::clicked, _activity_window, &QDialog::hide);
    connect(_log_view->document(), &QTextDocument::blockCountChanged, this, [this](int count) {
        if (!_activity_window || !_activity_window->isHidden() || count <= 1)
            return;
        ++_unread_log_events;
        if (_activity_button != nullptr)
            _activity_button->setToolTip(tr("Logs (Ctrl+L) — %1 new").arg(_unread_log_events));
    });
}

}
