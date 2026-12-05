#include "logi/flow/ui/AppIcons.hpp"
#include "logi/flow/ui/ClipboardController.hpp"
#include "logi/flow/ui/EdgeDetector.hpp"
#include "logi/flow/ui/MainWindow.hpp"
#include "logi/flow/ui/PortalClipboard.hpp"
#include "logi/flow/ui/PortalEdgeDetector.hpp"
#include "logi/flow/ui/TopologyCanvas.hpp"
#include "logi/flow/ui/TrayIcon.hpp"

#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QEventLoop>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPalette>
#include <QPixmap>
#include <QProcess>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSignalBlocker>
#include <QSocketNotifier>
#include <QStatusBar>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTextDocument>
#include <QTimer>

#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace logi::flow::ui {
struct PortalEdgeDetectorTestAccess {
    static quint64 generation(const PortalEdgeDetector& detector) { return detector._generation; }
    static void disableRealHelper(PortalEdgeDetector& detector) { detector._program = QStringLiteral("/bin/false"); }
    static bool armed(const PortalEdgeDetector& detector) { return detector._armed; }
    static bool guardPending(const PortalEdgeDetector& detector) { return detector._guard_pending; }
    static void helperEvent(PortalEdgeDetector& detector, const char* command) { detector._process->write(command); }
};
struct MainWindowEdgeTestAccess {
    static void dragCardsAcrossStatusRefresh() {
        MainWindow window(nullptr, true);
        window._use_portal = false;
        const QString status =
            "ok protocolVersion=2 capabilities=multi-peer daemonInstance=drag-test peerCount=2 "
            "peer0.id=drag-A peer0.host=Alpha peer0.channel=1 peer0.paired=1 peer0.connected=1 "
            "peer0.ready=1 peer0.connection=1 "
            "peer1.id=drag-B peer1.host=Beta peer1.channel=2 peer1.paired=1 peer1.connected=1 "
            "peer1.ready=1 peer1.connection=2 ";
        window.handleControlResponse("status", status);
        window.show();
        QApplication::processEvents();
        struct Visibility : QObject {
            int hides = 0;
            bool eventFilter(QObject*, QEvent* event) override {
                if (event->type() == QEvent::Hide)
                    ++hides;
                return false;
            }
        } visibility;
        auto send = [](QWidget* card, QEvent::Type type, QPoint screen, Qt::MouseButton button,
                       Qt::MouseButtons buttons) {
            QMouseEvent event(type, card->mapFromGlobal(screen), screen, button, buttons, Qt::NoModifier);
            QApplication::sendEvent(card, &event);
        };
        const auto drag = [&](QFrame* card, const QString& id, int side, bool blocked = false) {
            card->installEventFilter(&visibility);
            auto* title = card->findChild<QLabel*>("hostCardTitle");
            if (!title || !title->testAttribute(Qt::WA_TransparentForMouseEvents))
                throw std::runtime_error("card title intercepts drag gestures");
            const auto start = title->mapToGlobal(title->rect().center());
            const auto local = window._local_card_frame->mapToGlobal(window._local_card_frame->rect().center());
            const auto end = local + QPoint(side == EdgeDetector::Left ? -150 : 150, 0);
            send(card, QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
            send(card, QEvent::MouseMove, end, Qt::NoButton, Qt::LeftButton);
            if (window._drag_peer_id != id || !window._drag_ghost_label || window._drag_ghost_label->isHidden())
                throw std::runtime_error("drag did not start from the intended peer card");
            const auto hint = window._placement_label->text();
            window.handleControlResponse("status", status + "peer0.sessionFrames=17 peer1.sessionFrames=25");
            if (visibility.hides || window._drag_peer_id != id || window._drag_ghost_label->isHidden() ||
                window._placement_label->text() != hint)
                throw std::runtime_error("status polling cancelled the card grab or reset its drag feedback");
            const auto previous = window._peer_placements.side(id);
            send(card, QEvent::MouseButtonRelease, end, Qt::LeftButton, Qt::NoButton);
            if (!window._drag_peer_id.isEmpty() || !window._drag_ghost_label->isHidden() ||
                window._peer_placements.side(id) != (blocked ? previous : std::optional(side)))
                throw std::runtime_error("dropping a card did not apply the intended assignment");
            card->removeEventFilter(&visibility);
        };
        drag(window._peer_card_frame, "drag-A", EdgeDetector::Left);
        drag(window._secondary_peer_card_frame, "drag-B", EdgeDetector::Right);
        drag(window._secondary_peer_card_frame, "drag-B", EdgeDetector::Left, true);
        window.handleControlResponse("status", status);
        if (!window._placement_label->text().contains("already assigned"))
            throw std::runtime_error("status polling erased the occupied-edge explanation");
    }

    static void clipboardUsesHandoffNotSelectedStatus() {
        MainWindow window(nullptr, true);
        window._use_portal = false;
        QStringList commands;
        delete window._clipboard_controller;
        window._clipboard_controller = new ClipboardController(
            {
                .send = [&](const QString& command, ClipboardController::Completion) { commands.append(command); },
                .clipboard = {
                    .read = [] { return std::optional(ClipboardSnapshot{{}, QByteArray("current-local-copy")}); },
                    .applyText = [](const QString&) { return false; },
                    .applyFiles = [](const QList<QUrl>&) { return false; },
                },
            },
            &window);
        const QString status =
            "ok protocolVersion=2 capabilities=multi-peer daemonInstance=test-daemon "
            "peerCount=2 selectedPeerId=B handoffPeerId=A handoffConnection=10 handoffRequestId=5 "
            "peer0.id=A peer0.host=Alpha peer0.connection=10 peer0.enabled=true peer0.connected=1 "
            "peer0.ready=1 peer0.paired=1 peer0.clipboardPending=1 peer0.clipboardId=collision "
            "peer1.id=B peer1.host=Beta peer1.connection=20 peer1.enabled=true peer1.connected=1 "
            "peer1.ready=1 peer1.paired=1 peer1.clipboardPending=1 peer1.clipboardId=collision";
        window.handleControlResponse("status", status);
        if (commands.size() != 1 || !commands[0].startsWith("clipboard pull ") ||
            !commands[0].contains("peer-id=A connection=10"))
            throw std::runtime_error("UI clipboard broker followed selected B instead of actual handoff A");
        window.handleControlResponse("status", status + " selectedPeerId=A");
        if (commands.size() != 1)
            throw std::runtime_error("status/manual inspection selection replayed an unrelated clipboard offer");
        window.applyPeerPlacementFor("A", 0, false);
        window.applyPeerPlacementFor("B", 1, false);
        window.beginPeerHandoff(*window.edgePeer(1), 1, .25);
        if (commands.size() != 2 || !commands[1].startsWith("clipboard format=text/plain ") ||
            !commands[1].contains("peer-id=B connection=20"))
            throw std::runtime_error("assigned B edge failed to publish only the authoritative local selection to B");
        window.handleControlResponse("status", status + " selectedPeerId=A");
        if (commands.size() != 2 || window._clipboard_peer_id != "B")
            throw std::runtime_error("stale handoff/status selection replaced the edge-pinned clipboard destination");
        if (!window.findChildren<QTcpSocket*>().isEmpty() || window._portal_detector->isActive() ||
            window._portal_clipboard->requested() || window._daemon_manager->ownsDaemon())
            throw std::runtime_error("clipboard routing regression accessed live services");
    }
    static void multiPeerRoutingAndAcknowledgements() {
        MainWindow window(nullptr, true);
        window._use_portal = false;
        const QString base =
            "ok protocolVersion=2 capabilities=multi-peer daemonInstance=test-daemon "
            "selectedPeerId=B peerCount=2 flowEnabled=1 flowMouseLocal=1 "
            "peer0.id=A peer0.host=Alpha peer0.address=192.0.2.1 peer0.channel=1 "
            "peer0.enabled=true peer0.connected=1 peer0.paired=1 peer0.ready=1 peer0.connection=10 "
            "peer0.peerFlow.ackSeq=1 peer0.peerFlow.ackTarget=1 peer0.ackRequestId=0 "
            "peer1.id=B peer1.host=Beta peer1.address=192.0.2.2 peer1.channel=2 "
            "peer1.enabled=true peer1.connected=1 peer1.paired=1 peer1.ready=0 peer1.connection=20 "
            "peer1.peerFlow.ackSeq=1 peer1.peerFlow.ackTarget=2 peer1.ackRequestId=0 ";
        window.handleControlResponse("status", base);
        if (window._peer_card_frame->property("peerId") != "A" ||
            window._secondary_peer_card_frame->property("peerId") != "B" ||
            window._peer_card_state_label->text() != "● Connected" ||
            window._secondary_peer_card_state_label->text() != "● Connecting" ||
            !window._connected_label->text().contains("1 of 2") ||
            window._secondary_peer_card_frame->contextMenuPolicy() != Qt::CustomContextMenu ||
            window._secondary_peer_card_frame->focusPolicy() != Qt::StrongFocus)
            throw std::runtime_error(
                "peer cards borrowed selected-peer readiness or secondary is not interactive/accessible");
        if (window._peer_placements.side("A") || window._peer_placements.side("B"))
            throw std::runtime_error("two peers inherited a shared implicit/global placement");
        if (!window.applyPeerPlacementFor("A", 0, true) || !window.applyPeerPlacementFor("B", 1, true) ||
            window.applyPeerPlacementFor("B", 0, true) || window._peer_placements.side("A") != 0 ||
            window._peer_placements.side("B") != 1 || !window._placement_label->text().contains("already assigned"))
            throw std::runtime_error("independent card placement silently overwrote a collision");
        if (!window.edgePeer(0) || window.edgePeer(0)->id != "A" || !window.edgePeer(1) ||
            window.edgePeer(1)->id != "B" || window.edgePeer(2))
            throw std::runtime_error("assigned edge routing used selected status peer or an unassigned fallback");
        window.handleControlResponse("status", base + "peer0.connected=0 peer0.ready=0 peer1.ready=1");
        if (window.edgePeer(0)->switchable() || window.edgePeer(0)->id != "A" || !window.edgePeer(1)->switchable())
            throw std::runtime_error("offline assigned edge substituted a different ready peer");
        window.handleControlResponse("status", base + "peer1.ready=1");
        window._handoff = MainWindow::Handoff{"A", "10", "test-daemon", 77, window._peer_placements.generation(), true};
        window._edge_auto.waitingForSwitchAck = true;
        window.handleControlResponse("status", base + "peer1.ready=1 peer1.peerFlow.ackSeq=2 peer1.ackRequestId=77");
        if (!window._edge_auto.waitingForSwitchAck)
            throw std::runtime_error("B's ACK completed A's physical handoff");
        window.handleControlResponse("status", base +
                                                   "peer1.ready=1 peer1.peerFlow.ackSeq=2 peer1.ackRequestId=77 "
                                                   "peer0.peerFlow.ackSeq=2 peer0.ackRequestId=76");
        if (!window._edge_auto.waitingForSwitchAck)
            throw std::runtime_error("wrong request ID completed a physical handoff");
        window.handleControlResponse("status", base +
                                                   "peer1.ready=1 peer1.peerFlow.ackSeq=2 peer1.ackRequestId=77 "
                                                   "peer0.peerFlow.ackSeq=3 peer0.ackRequestId=77");
        if (window._edge_auto.waitingForSwitchAck)
            throw std::runtime_error("matching peer/session/request ACK did not complete the handoff");
        window._log_view->clear();
        const QString simultaneous =
            base +
            "peer1.ready=1 peer0.peerFlow.seq=1 peer0.peerFlow.direction=0 peer0.peerFlow.position=0.2 "
            "peer1.peerFlow.seq=1 peer1.peerFlow.direction=1 peer1.peerFlow.position=0.8";
        window.handleControlResponse("status", simultaneous);
        if (window._log_view->toPlainText().count("Peer returned: no cursor warp attempted") != 1)
            throw std::runtime_error("B inherited A's cleared return authority within the same status snapshot");
        window._log_view->clear();
        window.handleControlResponse("status", simultaneous + " peer0.peerFlow.seq=2 peer1.peerFlow.seq=2");
        if (window._log_view->toPlainText().contains("Peer returned:"))
            throw std::runtime_error("ambiguous simultaneous returns without handoff provenance moved the cursor");
        auto reordered = base;
        reordered.replace("peer0.", "TEMP.").replace("peer1.", "peer0.").replace("TEMP.", "peer1.");
        window.handleControlResponse("status", reordered + "selectedPeerId=A peer0.ready=1");
        if (window._peer_card_frame->property("peerId") != "A" ||
            window._secondary_peer_card_frame->property("peerId") != "B" || window._peer_placements.peerAt(0) != "A" ||
            window._peer_placements.peerAt(1) != "B")
            throw std::runtime_error("status reorder swapped card identity or independent edge assignments");
        window._handoff = MainWindow::Handoff{"A", "10", "test-daemon", 78, window._peer_placements.generation(), true};
        window._edge_auto.waitingForSwitchAck = true;
        window.handleControlResponse("status",
                                     base + "peer0.connection=11 peer0.peerFlow.ackSeq=4 peer0.ackRequestId=78");
        if (window._handoff || window._edge_auto.waitingForSwitchAck)
            throw std::runtime_error("replacement connection retained stale in-flight handoff authority");
        window.handleControlResponse(
            "status",
            "ok protocolVersion=2 capabilities=multi-peer daemonInstance=test-daemon "
            "peerCount=1 peer0.id=B peer0.host=Beta peer0.channel=2 peer0.connection=20 peer0.paired=1 "
            "peer0.connected=1 peer0.ready=1 peer0.enabled=true");
        if (window._secondary_peer_card_frame->property("peerId") != "B" ||
            window._secondary_peer_card_frame->isHidden() || !window._peer_card_frame->isHidden() ||
            window._peer_placements.peerAt(1) != "B" || window.edgePeer(0))
            throw std::runtime_error("removing A moved B's widget identity or rerouted A's old edge");
        if (!window.findChildren<QTcpSocket*>().isEmpty() || window._portal_detector->isActive() ||
            window._portal_clipboard->requested() || window._daemon_manager->ownsDaemon())
            throw std::runtime_error("multi-peer routing tests accessed a daemon, device or real portal");
    }
    static void sharedHorizontalOverridesOfflineLocalSide() {
        MainWindow window(nullptr, true);
        window._use_portal = false;

        const QString offlineStatus =
            "ok protocolVersion=2 capabilities=multi-peer daemonInstance=test-daemon "
            "peerCount=2 flowEnabled=1 flowMouseLocal=1 "
            "peer0.id=A peer0.host=Alpha peer0.address=192.0.2.1 peer0.channel=1 "
            "peer0.enabled=true peer0.connected=0 peer0.paired=1 peer0.ready=0 peer0.connection=0 "
            "peer1.id=B peer1.host=Beta peer1.address=192.0.2.2 peer1.channel=2 "
            "peer1.enabled=true peer1.connected=0 peer1.paired=1 peer1.ready=0 peer1.connection=0";
        window.handleControlResponse("status", offlineStatus);
        if (!window.applyPeerPlacementFor("A", EdgeDetector::Left, false) ||
            !window.applyPeerPlacementFor("B", EdgeDetector::Right, false))
            throw std::runtime_error("failed to seed offline local placements");
        const QString onlineRight =
            "ok protocolVersion=2 capabilities=multi-peer daemonInstance=test-daemon "
            "peerCount=2 flowEnabled=1 flowMouseLocal=1 "
            "peer0.id=A peer0.host=Alpha peer0.address=192.0.2.1 peer0.channel=1 "
            "peer0.enabled=true peer0.connected=1 peer0.paired=1 peer0.ready=1 peer0.connection=10 "
            "peer0.horizontalSide=right "
            "peer1.id=B peer1.host=Beta peer1.address=192.0.2.2 peer1.channel=2 "
            "peer1.enabled=true peer1.connected=0 peer1.paired=1 peer1.ready=0 peer1.connection=0";
        window.handleControlResponse("status", onlineRight);
        if (window._peer_placements.side("A") != EdgeDetector::Right || window._peer_placements.side("B").has_value())
            throw std::runtime_error("authoritative horizontalSide failed to override colliding offline local edge");

        window._edge_test_only = false;
        if (window.applyPeerPlacementFor("A", EdgeDetector::Top, true) ||
            !window._placement_label->text().contains("Left and Right"))
            throw std::runtime_error("shared two-peer horizontal layout did not enforce Left/Right");
        window._edge_test_only = true;
    }
    static void uxActivityLogAndCardControls() {
        MainWindow window(nullptr, true);
        if (!window._activity_window || !window._activity_button || !window._activity_window->isHidden() ||
            !window._activity_window->isAncestorOf(window._log_view) ||
            window.centralWidget()->isAncestorOf(window._log_view))
            throw std::runtime_error("activity log should live in a separate hidden window");
        window._log_view->append("Diagnostic line 1");
        if (!window._activity_button->toolTip().contains("1 new"))
            throw std::runtime_error("hidden activity log did not update button tooltip count");
        window.openActivityLog();
        if (window._activity_window->isHidden() || window._unread_log_events != 0)
            throw std::runtime_error("opening activity log window did not display it and clear unread count");
        window._activity_window->hide();
        if (!window._topology_canvas->primaryPeerCard().menuButton ||
            !window._topology_canvas->secondaryPeerCard().menuButton ||
            !window._topology_canvas->primaryPeerCard().icon || !window._topology_canvas->localCard().icon)
            throw std::runtime_error("peer cards are missing visible action menu buttons or monitor glyphs");
        if (window.findChild<QStatusBar*>() != nullptr)
            throw std::runtime_error("redundant bottom QStatusBar should not be created");
        window.handleControlResponse(
            "status",
            "ok protocolVersion=2 capabilities=multi-peer daemonInstance=ux-test flowEnabled=1 flowMouseLocal=1 "
            "peerCount=1 peer0.id=A peer0.host=Alpha peer0.address=192.0.2.1 peer0.channel=1 "
            "peer0.enabled=true peer0.connected=1 peer0.paired=1 peer0.ready=1 peer0.connection=10");
        if (window._local_card_state_label->text() != "● Active" ||
            !window._local_card_frame->property("cursorHere").toBool() ||
            !window._peer_card_frame->property("online").toBool() || window._advertise_btn->isHidden() ||
            window._advertise_btn->text() != "+ Add computer")
            throw std::runtime_error("single-peer multi-peer view missing active local pill or header add action");
        window.handleControlResponse(
            "status",
            "ok protocolVersion=2 capabilities=multi-peer daemonInstance=ux-test flowEnabled=1 flowMouseLocal=1 "
            "peerCount=2 peer0.id=A peer0.host=Alpha peer0.address=192.0.2.1 peer0.channel=1 "
            "peer0.enabled=true peer0.connected=1 peer0.paired=1 peer0.ready=1 peer0.connection=10 "
            "peer1.id=B peer1.host=Beta peer1.address=192.0.2.2 peer1.channel=2 "
            "peer1.enabled=true peer1.connected=0 peer1.paired=1 peer1.ready=0 peer1.connection=0");
        if (!window._advertise_btn->isHidden() || window._secondary_peer_card_frame->property("online").toBool())
            throw std::runtime_error("full two-peer view kept add action visible or failed to dim offline peer");
    }
    static void startupPermissionPolicy() {
        ClipboardStartupPolicy startup;
        if (startup.takeRequest(false, false) || startup.attempted() || startup.takeRequest(true, true) ||
            startup.attempted())
            throw std::runtime_error("Flow-off/opt-out or pending pointer approval consumed startup consent");
        if (!startup.takeRequest(true, false) || !startup.attempted())
            throw std::runtime_error("eligible startup did not consume exactly one permission attempt");
        for (int i = 0; i < 100; ++i)
            if (startup.takeRequest(true, false))
                throw std::runtime_error("polling/reconnect/denial retried startup clipboard consent");
        ClipboardStartupPolicy manual;
        manual.manualAction();
        if (manual.takeRequest(true, false))
            throw std::runtime_error("manual permission action was followed by another automatic request");

        MainWindow window(nullptr, true);
        if (!window._clipboard_startup_check->isChecked() ||
            !window._settings_window->isAncestorOf(window._clipboard_portal_button) ||
            window.centralWidget()->isAncestorOf(window._clipboard_portal_button))
            throw std::runtime_error("clipboard startup defaults or settings-only retry controls changed");
        window._clipboard_startup_check->setChecked(false);
        window.updateClipboardStartup();
        if (window._portal_clipboard->requested() || window._clipboard_startup.attempted() ||
            QSettings().contains("clipboard/setupAtStartup"))
            throw std::runtime_error("edge-test-only mode requested permission or persisted startup preferences");
    }
    static void interfacePresentation() {
        MainWindow window(nullptr, true);
        if (QApplication::palette().color(QPalette::Active, QPalette::Window) != QColor("#18181a") ||
            contrast(QApplication::palette().color(QPalette::WindowText), QColor("#18181a")) < 4.5 ||
            contrast(QApplication::palette().color(QPalette::Disabled, QPalette::WindowText), QColor("#18181a")) < 4.5)
            throw std::runtime_error("native window decoration palette does not match the dark interface");
        if (!window.windowFlags().testFlag(Qt::FramelessWindowHint) ||
            !window.findChild<QPushButton*>("windowMinButton") || !window.findChild<QPushButton*>("windowMaxButton") ||
            !window.findChild<QPushButton*>("windowCloseButton"))
            throw std::runtime_error("custom integrated window headerbar controls are missing");
        DaemonStatus status;
        status.connected = status.paired = true;
        status.ready = false;
        status.localChannel = 0;
        status.peer = {
            "DESKTOP-WITH-A-LONG-NAME", "192.0.2.1", 1, true, true, {}, false, false, {}, {}, 0, {}, {}, 0, {}};
        window._status_model.accept(status);
        const QString reason = "Desktop approval denied — turn Flow off/on to retry";
        window._edge_label->setText(reason);
        window.updateStatusDisplay();
        if (window._connected_label->text().contains("routing") || window._edge_label->text() != reason)
            throw std::runtime_error("status display overstates readiness or hides the portal safety reason");
        status.ready = true;
        status.peers = {status.peer,
                        {"SECOND-COMPUTER-WITH-A-LONG-NAME",
                         "192.0.2.2",
                         2,
                         true,
                         false,
                         {},
                         false,
                         false,
                         {},
                         {},
                         0,
                         {},
                         {},
                         0,
                         {}}};
        window._status_model.accept(status);
        window.updateStatusDisplay();
        if (window._topology_canvas->localCard().role->text() != "CHANNEL 1" ||
            window._topology_canvas->primaryPeerCard().role->text() != "CHANNEL 2" ||
            window._topology_canvas->secondaryPeerCard().role->text() != "CHANNEL 3" ||
            window._flow_channel_label->text() != "Local Channel 1" ||
            !window._flow_channel_label->toolTip().contains("0"))
            throw std::runtime_error("Channel labels changed one-based numbering or hid the protocol value");
        if (window._secondary_peer_card_frame->isHidden() ||
            window._secondary_peer_card_state_label->text() != "● Offline" ||
            window._peer_card_detail_label->isHidden() || !window._peer_card_detail_label->text().contains("192.0.2.1"))
            throw std::runtime_error(
                "three-computer presentation hides peer metadata or overstates second-peer connectivity");
        auto* clear = window.findChild<QPushButton*>("clearActivity");
        if (!clear)
            throw std::runtime_error("activity clear action missing");
        window._log_view->append("Synthetic activity only");
        clear->click();
        if (!window._log_view->document()->isEmpty())
            throw std::runtime_error("clear activity did not clear the view");
        for (int i = 0; i < 1010; ++i)
            window._log_view->append("Synthetic activity only");
        if (window._log_view->document()->blockCount() > 1000)
            throw std::runtime_error("activity view is unbounded");
        auto* scroll = window.findChild<QScrollArea*>("contentScroll");
        if (!scroll)
            throw std::runtime_error("short-window scroll container missing");
        window.resize(820, 300);
        window.show();
        QApplication::processEvents();
        if (scroll->widget()->width() > scroll->viewport()->width() || scroll->verticalScrollBar()->maximum() <= 0)
            throw std::runtime_error("compact window clips content instead of scrolling vertically");
        if (window.centralWidget()->findChild<QFrame*>("summaryBand") != nullptr)
            throw std::runtime_error("summary band should live in the Activity window, not the main dashboard");
        auto* settingsPanel = window.findChild<QFrame*>("edgeControls");
        for (auto* button : window.centralWidget()->findChildren<QPushButton*>())
            if (button->text() == "Refresh")
                throw std::runtime_error("dashboard still exposes a manual refresh button");
        if (!settingsPanel || !window._settings_window->isAncestorOf(settingsPanel) ||
            window.centralWidget()->isAncestorOf(settingsPanel) ||
            !window._settings_window->isAncestorOf(window._input_device_combo) ||
            !window._settings_window->isAncestorOf(window._flow_keyboard_combo) ||
            window._settings_button->icon().isNull() || window._settings_button->accessibleName().isEmpty())
            throw std::runtime_error("input settings were not moved into an accessible separate window");
        const auto settings = window._settings_window;
        window._settings_button->click();
        QApplication::processEvents();
        if (!settings->isVisible() || settings->isModal())
            throw std::runtime_error("settings window did not open non-modally");
        settings->close();
        window._settings_button->click();
        QApplication::processEvents();
        if (window._settings_window != settings || window.findChildren<QDialog*>("settingsWindow").size() != 1 ||
            window.findChildren<QDialog*>().size() != 2)
            throw std::runtime_error("reopening settings created duplicate controls/windows");
        auto* settingsScroll = window.findChild<QScrollArea*>("settingsScroll");
        settings->resize(settings->minimumWidth(), 360);
        QApplication::processEvents();
        if (!settingsScroll || settingsScroll->widget()->width() > settingsScroll->viewport()->width())
            throw std::runtime_error("compact settings window clips controls horizontally");
        settings->reject();
        if (!window.isVisible())
            throw std::runtime_error("closing settings also closed the dashboard");
        for (auto* label : window.findChildren<QLabel*>("metricMeta")) {
            label->ensurePolished();
            if (contrast(label->palette().color(QPalette::WindowText), QColor("#212226")) < 4.5)
                throw std::runtime_error("secondary interface text lacks readable contrast");
        }
        window.hide();
        if (!window.findChildren<QTcpSocket*>().isEmpty() || window._daemon_manager->ownsDaemon())
            throw std::runtime_error("presentation tests accessed the daemon");
    }
    static void statusAvailability() {
        MainWindow window(nullptr, true);
        TrayIcon tray(&window);
        auto* trayIcon = tray.findChild<QSystemTrayIcon*>();
        if (!trayIcon)
            throw std::runtime_error("tray icon missing");
        if (appIcon().isNull() || appIcon().pixmap(64, 64).isNull() ||
            trayStatusIcon(TrayIconState::Disconnected).isNull() || trayStatusIcon(TrayIconState::Connected).isNull() ||
            trayStatusIcon(TrayIconState::Paused).isNull() || trayIcon->icon().isNull())
            throw std::runtime_error("app or tray icon is missing");
        int notifications = 0;
        DaemonStatus lastNotification;
        QObject::connect(&window, &MainWindow::statusUpdated, &window,
                         [&](const DaemonStatus& status, const PeerTopology&) {
                             ++notifications;
                             lastNotification = status;
                         });
        window.handleControlResponse("status", "ok connected=0 ready=0 paired=0 flowEnabled=1 flowChannel=0");
        if (!window._peer_cards_container->isHidden() || !window._peer_card_frame->isHidden() ||
            window._local_card_title_label->text().isEmpty())
            throw std::runtime_error("an unpaired status displayed a placeholder peer card");
        const QString connected =
            "ok connected=1 ready=1 paired=1 flowEnabled=1 flowMouseLocal=1 "
            "peer=offline-test peerAddress=192.0.2.1 peerChannel=1 flowChannel=0 sessionKeyId=test "
            "sessionFrames=42 clipboardPending=1 clipboardId=synthetic clipboardFormat=file ";
        auto provisional = connected;
        provisional.replace("paired=1", "paired=0").replace("ready=1", "ready=0");
        window.handleControlResponse("status", provisional);
        if (window._connected_label->text() != "Pairing · waiting for peer confirmation" ||
            window._peer_card_state_label->text() != "● Pairing" ||
            !window._enabled_label->text().contains("may take over a minute") ||
            window._advertising_label->text() != "Pairing in progress")
            throw std::runtime_error("provisional pairing still looks like stopped discovery or a ready connection");
        auto offline = connected;
        offline.replace("connected=1", "connected=0")
            .replace("ready=1", "ready=0")
            .replace("clipboardPending=1", "clipboardPending=0");
        window.handleControlResponse("status", offline);
        if (window._peer_card_state_label->text() != "● Offline" ||
            window._connected_label->text() != "Peer offline · pairing saved" ||
            window._local_card_state_label->text() != "● Active" || window._peer_cards_container->isHidden() ||
            !window._status_label->isHidden() || !window._connection_line_left->isHidden() ||
            !window._connection_line_right->isHidden() || !trayIcon->toolTip().contains("offline (pairing saved)"))
            throw std::runtime_error("saved pairing still presents as an online/connected peer");
        const auto preview = qEnvironmentVariable("FLOW_UI_SCREENSHOT_DIR");
        if (!preview.isEmpty()) {
            window.resize(1040, 900);
            window.show();
            QApplication::processEvents();
            if (!QDir().mkpath(preview) || !window.grab().save(preview + "/offline-peer.png"))
                throw std::runtime_error("could not save offline preview");
        }
        for (bool invalidResponse : {false, true}) {
            window.handleControlResponse("status", connected);
            if (window._peer_card_state_label->text() != "● Connected" ||
                !trayIcon->toolTip().contains("connected to") || window._connection_line_left->isHidden())
                throw std::runtime_error("reconnected peer did not recover live presentation");
            const auto before = notifications;
            window._pending_enabled_state = true;
            window._edge_auto.flowEnableInFlight = true;
            if (invalidResponse)
                window.handleControlResponse("status", "error synthetic invalid status");
            else
                window.handleDaemonStatusLoss(false);
            if (notifications != before + 1 || lastNotification.daemonAvailable || lastNotification.connected ||
                lastNotification.ready || lastNotification.clipboard.pending || lastNotification.localMouse ||
                !lastNotification.paired || window._pending_enabled_state || window._edge_auto.flowEnableInFlight ||
                window._peer_card_state_label->text() != "● Unknown" ||
                window._peer_card_title_label->text() != "offline-test" ||
                !window._peer_card_detail_label->text().contains("192.0.2.1") ||
                window._clipboard_label->text() != "Clipboard unavailable" || window._status_label->isHidden() ||
                !window._connection_line_left->isHidden() || window._flow_toggle_btn->isEnabled() ||
                window._unpair_btn->isEnabled() || !trayIcon->toolTip().contains("peer status unknown"))
                throw std::runtime_error("lost/invalid daemon status left stale live facts or lost pairing metadata");
        }
        QApplication::processEvents();
        if (!preview.isEmpty() && !window.grab().save(preview + "/service-unavailable.png"))
            throw std::runtime_error("could not save unavailable-service preview");
        window.handleControlResponse(
            "status", connected +
                          "peerCount=2 peer0.host=offline-test peer0.address=192.0.2.1 peer0.connected=1 "
                          "peer1.host=second peer1.address=192.0.2.2 peer1.connected=0");
        if (window._secondary_peer_card_state_label->text() != "● Offline")
            throw std::runtime_error("indexed secondary pairing was treated as connectivity");
        window.handleControlResponse(
            "status",
            connected + "peerCount=2 peer0.host=offline-test peer0.connected=1 peer1.host=second peer1.connected=1");
        if (window._secondary_peer_card_state_label->text() != "● Connected")
            throw std::runtime_error("explicit indexed secondary connectivity was ignored");
        window.handleDaemonStatusLoss(false);
        if (window._secondary_peer_card_state_label->text() != "● Unknown")
            throw std::runtime_error("indexed secondary state remained live after service loss");
        if (!window.findChildren<QTcpSocket*>().isEmpty() || window._portal_detector->isActive())
            throw std::runtime_error("offline presentation tests accessed live services");
        window._log_view->clear();
        window.onAdvertise();
        if (!window._log_view->toPlainText().contains("Sent: advertise ms 30000") ||
            window._log_view->toPlainText().contains("30000 pair"))
            throw std::runtime_error("Connect still dispatches destructive force-pair advertising");
        window.handleControlResponse("status",
                                     "ok connected=0 paired=0 advertising=1 pairing=1 advertiseRemainingMs=30000");
        if (window._connected_label->text() != "Looking for a peer to pair with…" ||
            window._advertise_btn->text() != "Searching…" || window._advertise_btn->isEnabled() ||
            !window._peer_cards_container->isHidden())
            throw std::runtime_error("Connect does not display its pending pairing search");
        MainWindow initiallyUnavailable(nullptr, true);
        initiallyUnavailable.handleControlResponse("status", "error no initial status");
        if (initiallyUnavailable._status_model.hasStatus() || initiallyUnavailable._flow_toggle_btn->isEnabled() ||
            initiallyUnavailable._peer_card_state_label->text() != "● Unknown" ||
            !initiallyUnavailable._peer_cards_container->isHidden())
            throw std::runtime_error("initial status failure invented peer connectivity or enabled stale controls");
    }
    static void spin(int ms) {
        QEventLoop loop;
        QTimer::singleShot(ms, &loop, &QEventLoop::quit);
        loop.exec();
    }
    static void handoffReconnectReusesPointerConsent() {
        if (!PortalEdgeDetector::compiledIn())
            return;
        MainWindow window(nullptr, true);
        window._use_portal = true;
        window._use_clipboard_portal = false;
        const QString ready =
            "ok protocolVersion=2 capabilities=multi-peer daemonInstance=recovery-test "
            "peerCount=2 flowEnabled=1 "
            "peer0.id=return-A peer0.host=Alpha peer0.channel=1 peer0.paired=1 peer0.connected=1 peer0.ready=1 "
            "peer0.connection=10 "
            "peer1.id=return-B peer1.host=Beta peer1.channel=2 peer1.paired=1 peer1.connected=1 peer1.ready=1 "
            "peer1.connection=20 ";
        window.handleControlResponse("status", ready + "flowMouseLocal=1");
        window.applyPeerPlacementFor("return-A", EdgeDetector::Left, false);
        window.applyPeerPlacementFor("return-B", EdgeDetector::Right, false);
        window._edge_test_only = false;
        window._auto_resume_timer.stop();
        window.updateAutomaticEdges();
        spin(150);
        auto& portal = *window._portal_detector;
        const auto generation = PortalEdgeDetectorTestAccess::generation(portal);
        if (!PortalEdgeDetectorTestAccess::armed(portal))
            throw std::runtime_error("fake multi-peer portal did not arm");

        window._handoff =
            MainWindow::Handoff{"return-B", "20", "recovery-test", 42, window._peer_placements.generation(), true};
        window._edge_auto.away = window._edge_auto.waitingForSwitchAck = true;
        window._clipboard_peer_id = "return-B";
        const auto recovered = ready + "peer1.connection=21 ";
        window.handleControlResponse("status", recovered + "flowMouseLocal=unknown peer1.ready=0");
        spin(100);
        if (window._handoff || window._edge_auto.waitingForSwitchAck || !window._clipboard_peer_id.isEmpty() ||
            window._edge_auto.blocked || !portal.isActive() || !portal.isSuspended() ||
            PortalEdgeDetectorTestAccess::armed(portal))
            throw std::runtime_error("reconnecting peer retained a stale handoff or revoked working consent");
        window._auto_resume_timer.stop();
        window.handleControlResponse("status", recovered + "flowMouseLocal=unknown");
        if (PortalEdgeDetectorTestAccess::armed(portal))
            throw std::runtime_error("peer reconnect authorized an edge without local mouse confirmation");
        window.handleControlResponse("status", recovered + "flowMouseLocal=1");
        spin(100);
        if (!PortalEdgeDetectorTestAccess::armed(portal) || !PortalEdgeDetectorTestAccess::guardPending(portal))
            throw std::runtime_error("confirmed local mouse did not start the no-switch guard");
        PortalEdgeDetectorTestAccess::helperEvent(portal, "TEST_GUARD\n");
        spin(1200);
        if (window._edge_auto.returnGuard || window._edge_auto.returning || window._edge_auto.ownershipWait ||
            !PortalEdgeDetectorTestAccess::armed(portal) || PortalEdgeDetectorTestAccess::guardPending(portal) ||
            PortalEdgeDetectorTestAccess::generation(portal) != generation)
            throw std::runtime_error("post-reconnect guard did not rearm the original consent session");
        if (!window.findChildren<QTcpSocket*>().isEmpty() || window._daemon_manager->ownsDaemon())
            throw std::runtime_error("reconnect recovery test accessed live Flow");
        window._edge_test_only = true;
    }
    static void delayedReturnOwnership() {
        if (!PortalEdgeDetector::compiledIn())
            return;
        QSettings().setValue("edge/automaticSwitching", false);
        MainWindow window(nullptr, true);
        window._edge_test_only = false;

        QObject::disconnect(window._portal_detector, &PortalEdgeDetector::edgeTriggered, &window,
                            &MainWindow::onEdgeTriggered);
        QObject::connect(window._portal_detector, &PortalEdgeDetector::edgeTriggered, &window,
                         [&] { window._edge_auto.away = window._edge_auto.waitingForSwitchAck = true; });
        const QString ready =
            "ok connected=1 ready=1 paired=1 flowEnabled=1 peerEnabled=true "
            "peer=offline-test peerAddress=192.0.2.1 peerChannel=1 flowChannel=0 sessionKeyId=test ";
        auto status = [&](unsigned sequence, const char* ownership) {
            window.handleControlResponse("status", ready + QString("peerFlow.seq=%1 peerFlow.direction=0 "
                                                                   "peerFlow.position=0.5 flowMouseLocal=%2")
                                                               .arg(sequence)
                                                               .arg(ownership));
        };
        status(1, "1");
        spin(100);
        const auto generation = PortalEdgeDetectorTestAccess::generation(*window._portal_detector);
        if (!PortalEdgeDetectorTestAccess::armed(*window._portal_detector))
            throw std::runtime_error("fake automatic helper did not arm");
        window.openSettings();
        spin(30);
        window._settings_window->close();
        if (!window._portal_detector->isActive() ||
            PortalEdgeDetectorTestAccess::generation(*window._portal_detector) != generation)
            throw std::runtime_error("opening/closing settings interrupted automatic edges");
        for (unsigned sequence : {2u, 5u}) {
            PortalEdgeDetectorTestAccess::helperEvent(*window._portal_detector, "TEST_EDGE\n");
            spin(50);
            status(sequence - 1, "unknown");
            status(sequence, "unknown");

            status(++sequence, "unknown");
            if (!window._edge_auto.returning || !window._edge_auto.returnGuard || window._edge_auto.blocked ||
                !window._portal_detector->isActive())
                throw std::runtime_error("repeated peer return erased the in-progress guarded return");
            spin(1200);
            status(sequence, "0");
            if (window._edge_auto.blocked || !window._portal_detector->isActive() ||
                PortalEdgeDetectorTestAccess::armed(*window._portal_detector))
                throw std::runtime_error("delayed return ownership closed consent or resumed without confirmation");
            status(sequence, "1");
            spin(100);
            if (!PortalEdgeDetectorTestAccess::armed(*window._portal_detector) ||
                !PortalEdgeDetectorTestAccess::guardPending(*window._portal_detector) ||
                PortalEdgeDetectorTestAccess::generation(*window._portal_detector) != generation)
                throw std::runtime_error("confirmed return did not reuse consent with a return guard");

            status(++sequence, "unknown");
            spin(50);
            if (window._edge_auto.blocked || !window._portal_detector->isActive() ||
                !window._portal_detector->isSuspended() ||
                PortalEdgeDetectorTestAccess::armed(*window._portal_detector))
                throw std::runtime_error("ownership gap did not disable capture while retaining consent");
            spin(1200);
            if (window._edge_auto.blocked || PortalEdgeDetectorTestAccess::armed(*window._portal_detector))
                throw std::runtime_error("ownership gap resumed capture without mouse confirmation");
            status(sequence, "1");
            spin(100);
            if (!PortalEdgeDetectorTestAccess::guardPending(*window._portal_detector) ||
                !window._edge_auto.ownershipWait)
                throw std::runtime_error("ownership recovery did not request a fresh no-switch guard");
            PortalEdgeDetectorTestAccess::helperEvent(*window._portal_detector, "TEST_GUARD\n");
            spin(1200);
            if (!PortalEdgeDetectorTestAccess::armed(*window._portal_detector) || window._edge_auto.returnGuard)
                throw std::runtime_error("guard did not automatically rearm for the next departure");
        }

        status(7, "unknown");
        spin(100);
        if (window._edge_auto.blocked || !window._edge_auto.ownershipWait || !window._portal_detector->isSuspended() ||
            PortalEdgeDetectorTestAccess::armed(*window._portal_detector))
            throw std::runtime_error("idle ownership loss closed consent or left capture armed");

        status(7, "unknown");
        status(7, "0");
        spin(1200);
        if (PortalEdgeDetectorTestAccess::armed(*window._portal_detector))
            throw std::runtime_error("remote/unavailable mouse authorized capture");
        status(7, "1");
        spin(100);
        if (!PortalEdgeDetectorTestAccess::guardPending(*window._portal_detector) || !window._edge_auto.ownershipWait ||
            window._edge_auto.blocked)
            throw std::runtime_error("idle ownership recovery skipped its no-switch guard");
        PortalEdgeDetectorTestAccess::helperEvent(*window._portal_detector, "TEST_GUARD\n");
        spin(1200);
        if (window._edge_auto.ownershipWait || !PortalEdgeDetectorTestAccess::armed(*window._portal_detector) ||
            PortalEdgeDetectorTestAccess::generation(*window._portal_detector) != generation)
            throw std::runtime_error("ownership recovery failed to reuse the original consent");

        window.pauseAutomaticEdges("synthetic revoked permission");
        const auto stoppedGeneration = PortalEdgeDetectorTestAccess::generation(*window._portal_detector);
        status(8, "1");
        spin(1200);
        if (!window._edge_auto.blocked || window._portal_detector->isActive() ||
            PortalEdgeDetectorTestAccess::generation(*window._portal_detector) != stoppedGeneration)
            throw std::runtime_error("real permission loss retried automatically");
        if (!window.findChildren<QTcpSocket*>().isEmpty() || window._daemon_manager->ownsDaemon())
            throw std::runtime_error("return policy test accessed the daemon");
        window._edge_test_only = true;
    }
    static double contrast(const QColor& foreground, const QColor& background) {
        auto luminance = [](const QColor& color) {
            auto linear = [](double value) {
                return value <= .04045 ? value / 12.92 : std::pow((value + .055) / 1.055, 2.4);
            };
            return .2126 * linear(color.redF()) + .7152 * linear(color.greenF()) + .0722 * linear(color.blueF());
        };
        const auto a = luminance(foreground), b = luminance(background);
        return (std::max(a, b) + .05) / (std::min(a, b) + .05);
    }
    static void readableControls(MainWindow& window) {
        window.ensurePolished();
        for (auto* control :
             {static_cast<QWidget*>(window._flow_toggle_btn), static_cast<QWidget*>(window._continuous_edge_test)}) {
            control->ensurePolished();
            if (contrast(control->palette().color(QPalette::Active, QPalette::WindowText), QColor("#1a1c1b")) < 4.5 ||
                contrast(control->palette().color(QPalette::Disabled, QPalette::WindowText), QColor("#1a1c1b")) < 4.5)
                throw std::runtime_error("edge option labels lack readable enabled/disabled contrast");
        }
        for (auto* picker : {window._edge_backend_combo, window._input_device_combo, window._flow_keyboard_combo}) {
            picker->ensurePolished();
            if (contrast(picker->palette().color(QPalette::Active, QPalette::Text), QColor("#202523")) < 4.5)
                throw std::runtime_error("picker text lacks readable dark-theme contrast");
        }
        auto* toggle = window._continuous_edge_test;
        const bool wasEnabled = toggle->isEnabled();
        toggle->setEnabled(true);
        toggle->resize(toggle->sizeHint());
        const bool checked = toggle->isChecked();
        const QPointF point(toggle->width() - 2, toggle->height() / 2);
        const QPointF globalPoint = toggle->mapToGlobal(point);
        QMouseEvent press(QEvent::MouseButtonPress, point, globalPoint, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QMouseEvent release(QEvent::MouseButtonRelease, point, globalPoint, Qt::LeftButton, Qt::NoButton,
                            Qt::NoModifier);
        QApplication::sendEvent(toggle, &press);
        QApplication::sendEvent(toggle, &release);
        if (toggle->isChecked() == checked)
            throw std::runtime_error("full toggle label is not clickable");
        QKeyEvent spaceDown(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier);
        QKeyEvent spaceUp(QEvent::KeyRelease, Qt::Key_Space, Qt::NoModifier);
        QApplication::sendEvent(toggle, &spaceDown);
        QApplication::sendEvent(toggle, &spaceUp);
        if (toggle->isChecked() != checked)
            throw std::runtime_error("toggle keyboard activation changed");
        toggle->setEnabled(wasEnabled);
        const auto preview = qEnvironmentVariable("FLOW_UI_SCREENSHOT_DIR");
        if (preview.isEmpty())
            return;

        window._portal_arm_button->hide();
        window._continuous_edge_test->hide();
        DaemonStatus status;
        status.connected = status.ready = status.paired = true;
        status.localChannel = 0;
        status.peer = {"DESKTOP-WORKSTATION", "192.0.2.1", 1, true, true, {}, false, false, {}, {}, 0, {}, {}, 0, {}};
        status.sessionFrames = 73;
        window._status_model.accept(status);
        window.updateStatusDisplay();
        window._status_label->setText("Preview");
        window._daemon_status_label->setText("Running · managed externally");
        window._daemon_toggle_btn->setText("External");
        window._edge_label->setText("Desktop approval ready · automatic edge armed");
        window._flow_toggle_btn->setEnabled(true);
        {
            const QSignalBlocker mouse(window._input_device_combo), keyboard(window._flow_keyboard_combo);
            window._input_device_combo->addItem("Logitech MX Master 3", QString());
            window._input_device_combo->setCurrentIndex(1);
            window._flow_keyboard_combo->addItem("Logitech MX Keys", QString());
            window._flow_keyboard_combo->setCurrentIndex(1);
        }
        window.resize(1040, 960);
        window.show();
        QApplication::processEvents();
        if (!QDir().mkpath(preview) || !window.grab().save(preview + "/edge-controls.png"))
            throw std::runtime_error("could not save offscreen controls preview");
        window.openSettings();
        QApplication::processEvents();
        if (!window._settings_window->grab().save(preview + "/settings.png"))
            throw std::runtime_error("could not save settings window preview");
        window._settings_window->close();
        window.resize(820, 620);
        QApplication::processEvents();
        if (!window.grab().save(preview + "/compact.png"))
            throw std::runtime_error("could not save compact preview");
        status.peers = {
            status.peer,
            {"SECOND-WINDOWS-COMPUTER", "192.0.2.2", 2, true, false, {}, false, false, {}, {}, 0, {}, {}, 0, {}}};
        window._status_model.accept(status);
        window.updateStatusDisplay();
        window._flow_toggle_btn->setEnabled(true);
        window.resize(1040, 1160);
        QApplication::processEvents();
        if (!window.grab().save(preview + "/three-computers.png"))
            throw std::runtime_error("could not save three-computer preview");
        status = {};
        status.localChannel = 0;
        window._status_model.accept(status);
        window.updateStatusDisplay();
        window._edge_label->setText("Desktop approval ready · waiting for a paired peer");
        window.resize(1040, 960);
        QApplication::processEvents();
        if (!window.grab().save(preview + "/unpaired.png"))
            throw std::runtime_error("could not save unpaired preview");
        window.hide();
        window._flow_toggle_btn->setEnabled(false);
        window.updateEdgeControlVisibility();
    }
    static void exerciseDisabledOperations(MainWindow& window) {
        const auto generation = PortalEdgeDetectorTestAccess::generation(*window._portal_detector);
        window.applyPeerPlacement(std::nullopt, false);
        window.applyPeerPlacement(std::nullopt, false);
        if (PortalEdgeDetectorTestAccess::generation(*window._portal_detector) != generation)
            throw std::runtime_error("unchanged automatic placement cancelled portal session");
        window.onAdvertise();
        window.onScan();
        window.onUnpair();
        window.onEnable();
        window.onDisable();
        window.onPeerEnable();
        window.onPeerDisable();
        window.sendControlCommand("switch direction=1 pos=0.5\n");

        window._flow_toggle_btn->setChecked(true);
        window.updateAutomaticEdges();
        window.onEdgeTriggered(1, 1, .5);
        window.onFlowKeyboardChanged(0);
        window.refreshHidDevices();
        window.onInputDeviceChanged(0);
        window.applyPeerPlacement(2, true);
        if (window.resolvedPeerPlacementSide() != 2)
            throw std::runtime_error("test mode must retain session-only edge placement");
    }
    static bool isolated(const MainWindow& window) {
        return window._edge_test_only && !window._poll_timer->isActive() && !window._daemon_manager->ownsDaemon() &&
               !window._portal_detector->isActive();
    }
    static void flowPolicy() {
        QSettings settings;
        settings.setValue("edge/automaticSwitching", false);
        MainWindow window(nullptr, true);
        if (window._portal_detector->isActive())
            throw std::runtime_error("test-only mode started automatic edges");
        window._edge_test_only = false;
        window.updateEdgeControlVisibility();
        if (!window._portal_arm_button->isHidden() || !window._continuous_edge_test->isHidden() ||
            window.findChild<QCheckBox*>("allowEdgeSwitching") ||
            window.findChild<QCheckBox*>("automaticEdgeSwitching"))
            throw std::runtime_error("normal UI still has separate edge-switching controls");
        const QString ready =
            "ok connected=1 ready=1 paired=1 flowEnabled=1 peerEnabled=true "
            "peer=offline-test peerAddress=192.0.2.1 peerChannel=1 flowChannel=0 sessionKeyId=test ";
        const auto off = QString(ready).replace("flowEnabled=1", "flowEnabled=0");
        const auto startupOff = QString(off)
                                    .replace("connected=1", "connected=0")
                                    .replace("ready=1", "ready=0")
                                    .replace("sessionKeyId=test", "sessionKeyId=");
        window.handleControlResponse("status", startupOff + "flowMouseLocal=1");
        if (window._portal_detector->isActive())
            throw std::runtime_error("Flow-off requested desktop approval");
        window.handleControlResponse(
            "status",
            "ok connected=0 ready=0 paired=0 peer= "
            "peerAddress= peerChannel=unknown flowChannel=0 flowEnabled=1 flowMouseLocal=unknown");
        spin(100);
        if (window._portal_detector->isActive() != PortalEdgeDetector::compiledIn())
            throw std::runtime_error("Flow-on startup did not request desktop approval before mouse activity");
        for (const auto* ownership : {"flowMouseLocal=unknown", "flowMouseLocal=0"}) {
            window.handleControlResponse("status", ready + ownership);
            if (PortalEdgeDetectorTestAccess::armed(*window._portal_detector))
                throw std::runtime_error("startup approval enabled capture without verified local ownership");
        }

        window.positionCursorFromPeerFlow(0, .5);
        spin(1200);
        window.handleControlResponse("status", ready + "flowMouseLocal=1");
        spin(100);
        if (window._edge_auto.blocked)
            throw std::runtime_error("initial readiness transition blocked automatic arming");
        if (PortalEdgeDetector::compiledIn() && !window._portal_detector->isActive())
            throw std::runtime_error("ready local mouse did not auto-arm");
        if (!PortalEdgeDetector::compiledIn()) {
            window._edge_test_only = true;
            return;
        }
        window.handleControlResponse("status", ready + "flowMouseLocal=unknown");
        if (window._edge_auto.blocked || !window._portal_detector->isSuspended() || !window._edge_auto.ownershipWait ||
            !window._edge_auto.returnGuard)
            throw std::runtime_error("startup peer return lost its guarded ownership-gap handling");
        window.pauseAutomaticEdges("synthetic permission loss");
        const auto generation = PortalEdgeDetectorTestAccess::generation(*window._portal_detector);
        window.updateAutomaticEdges();
        window.positionCursorFromPeerFlow(0, .5);
        window.updateAutomaticEdges();
        if (!window._edge_auto.blocked || window._portal_detector->isActive() ||
            PortalEdgeDetectorTestAccess::generation(*window._portal_detector) != generation)
            throw std::runtime_error("return or status retried after permission/session loss");
        window.handleControlResponse("status", off + "flowMouseLocal=1");
        window._edge_auto.flowEnableInFlight = true;
        window._pending_enabled_state = true;
        window.handleControlResponse("status", ready + "flowMouseLocal=1");
        if (window._portal_detector->isActive())
            throw std::runtime_error("unacknowledged Flow-on retried desktop approval");
        window.handleControlResponse("service-enable", "ok");
        window.handleControlResponse("status", off + "flowMouseLocal=1");
        if (window._edge_auto.blocked)
            throw std::runtime_error("stale Flow-off status canceled an acknowledged enable retry");
        window.handleControlResponse("status", ready + "flowMouseLocal=1");
        spin(1200);
        if (window._edge_auto.blocked || !PortalEdgeDetectorTestAccess::armed(*window._portal_detector) ||
            !PortalEdgeDetectorTestAccess::guardPending(*window._portal_detector))
            throw std::runtime_error("main Flow off/on failed to retry with a safety guard");
        const auto enabledGeneration = PortalEdgeDetectorTestAccess::generation(*window._portal_detector);
        window._pending_enabled_state = false;
        window.updateAutomaticEdges();
        spin(100);
        if (!window._portal_detector->isActive() || !window._portal_detector->isSuspended() ||
            PortalEdgeDetectorTestAccess::armed(*window._portal_detector) ||
            PortalEdgeDetectorTestAccess::generation(*window._portal_detector) != enabledGeneration)
            throw std::runtime_error("pending Flow-off did not suspend capture while retaining desktop approval");
        window.handleControlResponse("status", off + "flowMouseLocal=1");
        window._edge_auto.flowEnableInFlight = true;
        window._pending_enabled_state = true;
        window.handleControlResponse("service-enable", "ok");
        window.handleControlResponse("status", ready + "flowMouseLocal=1");
        spin(1200);
        if (window._edge_auto.blocked || !PortalEdgeDetectorTestAccess::armed(*window._portal_detector) ||
            !PortalEdgeDetectorTestAccess::guardPending(*window._portal_detector) ||
            PortalEdgeDetectorTestAccess::generation(*window._portal_detector) != enabledGeneration)
            throw std::runtime_error("Flow off/on re-prompted for pointer permission instead of reusing approval");
        window._edge_auto.flowEnableInFlight = true;
        window.handleControlResponse("service-enable", "error synthetic failure");
        window.handleControlResponse("status", ready + "flowMouseLocal=1");
        if (!window._edge_auto.blocked || window._edge_auto.flowEnableInFlight || window._portal_detector->isActive())
            throw std::runtime_error("failed Flow enable retried automatic edges");
        if (QSettings().value("edge/automaticSwitching").toBool())
            throw std::runtime_error("obsolete GUI setting was rewritten instead of using daemon Flow state");
        if (!window.findChildren<QTcpSocket*>().isEmpty())
            throw std::runtime_error("Flow policy test opened daemon sockets");
        window._edge_test_only = true;
    }
};
}

int main(int argc, char** argv) {
    if (argc >= 3 && QString(argv[1]) == "--portal-edge-helper-continuous") {
        QCoreApplication helper(argc, argv);
        unsigned configuration = 0, barrierSide = 1;
        auto output = [&](const char* event) {
            std::cout << "{\"event\":\"" << event << '"';
            if (configuration)
                std::cout << ",\"configuration\":\"" << configuration
                          << "\",\"barrierId\":" << configuration * 4 + barrierSide + 1;
            std::cout << "}\n" << std::flush;
        };
        QTimer heartbeat;
        QObject::connect(&heartbeat, &QTimer::timeout, [&] { output("heartbeat"); });
        heartbeat.start(30);
        QByteArray input;
        QSocketNotifier notifier(STDIN_FILENO, QSocketNotifier::Read);
        QObject::connect(&notifier, &QSocketNotifier::activated, [&] {
            char bytes[128];
            const auto size = ::read(STDIN_FILENO, bytes, sizeof(bytes));
            if (size <= 0) {
                helper.quit();
                return;
            }
            input.append(bytes, int(size));
            while (input.contains('\n')) {
                const auto end = input.indexOf('\n');
                const auto command = input.left(end);
                input.remove(0, end + 1);
                if (command == "CANCEL")
                    helper.quit();
                else if (command == "PAUSE")
                    output("paused");
                else if (command.startsWith("CONFIG ")) {
                    const auto parts = command.split(' ');
                    if (parts.size() != 3) {
                        helper.exit(1);
                        return;
                    }
                    configuration = parts[1].toUInt();
                    if (parts[2] != "-")
                        barrierSide = parts[2].split(',').front().toUInt();
                    output("configured");
                } else if (command == "TEST_EDGE")
                    std::cout << "{\"event\":\"edge\",\"side\":1,\"position\":0.5}\n" << std::flush;
                else if (command == "TEST_GUARD")
                    output("guarded");
                else
                    output("armed");
            }
        });
        output(helper.arguments().contains("prepare") ? "ready" : "armed");
        return helper.exec();
    }
    QApplication app(argc, argv);
    QApplication::setQuitOnLastWindowClosed(false);
    QTemporaryDir config;
    if (!config.isValid())
        return 1;
    QCoreApplication::setOrganizationName("LogiFlowEdgeModeTest");
    QCoreApplication::setApplicationName("IsolatedUI");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, config.path());
    try {
        logi::flow::ui::MainWindowEdgeTestAccess::flowPolicy();
        logi::flow::ui::MainWindowEdgeTestAccess::startupPermissionPolicy();
        logi::flow::ui::MainWindowEdgeTestAccess::delayedReturnOwnership();
        logi::flow::ui::MainWindowEdgeTestAccess::handoffReconnectReusesPointerConsent();
        logi::flow::ui::MainWindowEdgeTestAccess::interfacePresentation();
        logi::flow::ui::MainWindowEdgeTestAccess::statusAvailability();
        logi::flow::ui::MainWindowEdgeTestAccess::multiPeerRoutingAndAcknowledgements();
        logi::flow::ui::MainWindowEdgeTestAccess::sharedHorizontalOverridesOfflineLocalSide();
        logi::flow::ui::MainWindowEdgeTestAccess::uxActivityLogAndCardControls();
        logi::flow::ui::MainWindowEdgeTestAccess::dragCardsAcrossStatusRefresh();
        logi::flow::ui::MainWindowEdgeTestAccess::clipboardUsesHandoffNotSelectedStatus();
        logi::flow::ui::MainWindow window(nullptr, true);
        using Access = logi::flow::ui::MainWindowEdgeTestAccess;
        Access::readableControls(window);
        Access::exerciseDisabledOperations(window);
        QApplication::clipboard()->setText("offscreen clipboard must not dispatch control requests");
        QEventLoop loop;
        QTimer::singleShot(700, &loop, &QEventLoop::quit);
        loop.exec();
        if (!Access::isolated(window))
            throw std::runtime_error("test-only mode started daemon/portal/polling");
        for (auto* process : window.findChildren<QProcess*>())
            if (process->state() != QProcess::NotRunning)
                throw std::runtime_error("test mode launched a CLI job");
        if (!window.findChildren<QTcpSocket*>().isEmpty())
            throw std::runtime_error("test mode created control sockets");
        const QSettings settings;
        if (settings.contains("flow/peerPlacement"))
            throw std::runtime_error("test mode persisted peer placement");
    } catch (const std::exception& error) {
        std::cerr << "UI edge test mode: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
