#include "logi/flow/ui/MainWindow.hpp"
#include "logi/flow/ui/EdgeDetector.hpp"
#include "logi/flow/ui/PortalEdgeDetector.hpp"
#include "logi/flow/ui/PortalClipboard.hpp"
#include "logi/flow/ui/TrayIcon.hpp"
#include "logi/flow/ui/ClipboardController.hpp"

#include <QApplication>
#include <QClipboard>
#include <QEventLoop>
#include <QProcess>
#include <QSettings>
#include <QTemporaryDir>
#include <QTcpSocket>
#include <QTimer>
#include <QDir>
#include <QPalette>
#include <QPixmap>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QSocketNotifier>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QTextDocument>
#include <unistd.h>

#include <iostream>
#include <stdexcept>
#include <cmath>
#include <algorithm>

namespace logi::flow::ui {
struct PortalEdgeDetectorTestAccess {
    static quint64 generation(const PortalEdgeDetector& detector) { return detector.m_generation; }
    static void disableRealHelper(PortalEdgeDetector& detector) { detector.m_program = QStringLiteral("/bin/false"); }
    static bool armed(const PortalEdgeDetector& detector) { return detector.m_armed; }
    static bool guardPending(const PortalEdgeDetector& detector) { return detector.m_guardPending; }
    static void helperEvent(PortalEdgeDetector& detector, const char* command) { detector.m_process->write(command); }
};
struct MainWindowEdgeTestAccess {
    static void dragCardsAcrossStatusRefresh() {
        MainWindow window(nullptr, true);
        window.m_usePortal = false;
        const QString status = "ok protocolVersion=2 capabilities=multi-peer daemonInstance=drag-test peerCount=2 "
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
                if (event->type() == QEvent::Hide) ++hides;
                return false;
            }
        } visibility;
        auto send = [](QWidget* card, QEvent::Type type, QPoint screen, Qt::MouseButton button, Qt::MouseButtons buttons) {
            QMouseEvent event(type, card->mapFromGlobal(screen), screen, button, buttons, Qt::NoModifier);
            QApplication::sendEvent(card, &event);
        };
        const auto drag = [&](QFrame* card, const QString& id, int side, bool blocked = false) {
            card->installEventFilter(&visibility);
            auto* title = card->findChild<QLabel*>("hostCardTitle");
            if (!title || !title->testAttribute(Qt::WA_TransparentForMouseEvents))
                throw std::runtime_error("card title intercepts drag gestures");
            const auto start = title->mapToGlobal(title->rect().center());
            const auto local = window.m_localCardFrame->mapToGlobal(window.m_localCardFrame->rect().center());
            const auto end = local + QPoint(side == EdgeDetector::Left ? -150 : 150, 0);
            send(card, QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
            send(card, QEvent::MouseMove, end, Qt::NoButton, Qt::LeftButton);
            if (window.m_dragPeerId != id || !window.m_dragGhostLabel || window.m_dragGhostLabel->isHidden())
                throw std::runtime_error("drag did not start from the intended peer card");
            const auto hint = window.m_placementLabel->text();
            window.handleControlResponse("status", status + "peer0.sessionFrames=17 peer1.sessionFrames=25");
            if (visibility.hides || window.m_dragPeerId != id || window.m_dragGhostLabel->isHidden() ||
                window.m_placementLabel->text() != hint)
                throw std::runtime_error("status polling cancelled the card grab or reset its drag feedback");
            const auto previous = window.m_peerPlacements.side(id);
            send(card, QEvent::MouseButtonRelease, end, Qt::LeftButton, Qt::NoButton);
            if (!window.m_dragPeerId.isEmpty() || !window.m_dragGhostLabel->isHidden() ||
                window.m_peerPlacements.side(id) != (blocked ? previous : std::optional(side)))
                throw std::runtime_error("dropping a card did not apply the intended assignment");
            card->removeEventFilter(&visibility);
        };
        drag(window.m_peerCardFrame, "drag-A", EdgeDetector::Left);
        drag(window.m_secondaryPeerCardFrame, "drag-B", EdgeDetector::Right);
        drag(window.m_secondaryPeerCardFrame, "drag-B", EdgeDetector::Left, true);
        window.handleControlResponse("status", status);
        if (!window.m_placementLabel->text().contains("already assigned"))
            throw std::runtime_error("status polling erased the occupied-edge explanation");
    }

    static void clipboardUsesHandoffNotSelectedStatus() {
        MainWindow window(nullptr, true);
        window.m_usePortal = false;
        QStringList commands;
        delete window.m_clipboardController;
        window.m_clipboardController = new ClipboardController({
            .send = [&](const QString& command, ClipboardController::Completion) { commands.append(command); },
            .clipboard = {
                .read = [] { return std::optional(ClipboardSnapshot{{}, QByteArray("current-local-copy")}); },
                .applyText = [](const QString&) { return false; },
                .applyFiles = [](const QList<QUrl>&) { return false; },
            },
        }, &window);
        const QString status = "ok protocolVersion=2 capabilities=multi-peer daemonInstance=test-daemon "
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
        window.beginPeerHandoff(*window.edgePeer(1), 1, .25); // Fake clipboard sender only; no completion/switch/IO.
        if (commands.size() != 2 || !commands[1].startsWith("clipboard format=text/plain ") ||
            !commands[1].contains("peer-id=B connection=20"))
            throw std::runtime_error("assigned B edge failed to publish only the authoritative local selection to B");
        window.handleControlResponse("status", status + " selectedPeerId=A");
        if (commands.size() != 2 || window.m_clipboardPeerId != "B")
            throw std::runtime_error("stale handoff/status selection replaced the edge-pinned clipboard destination");
        if (!window.findChildren<QTcpSocket*>().isEmpty() || window.m_portalDetector->isActive() ||
            window.m_portalClipboard->requested() || window.m_daemonManager->ownsDaemon())
            throw std::runtime_error("clipboard routing regression accessed live services");
    }
    static void multiPeerRoutingAndAcknowledgements() {
        MainWindow window(nullptr, true); // Never launches normal UI services.
        window.m_usePortal = false;
        const QString base = "ok protocolVersion=2 capabilities=multi-peer daemonInstance=test-daemon "
            "selectedPeerId=B peerCount=2 flowEnabled=1 flowMouseLocal=1 "
            "peer0.id=A peer0.host=Alpha peer0.address=192.0.2.1 peer0.channel=1 "
            "peer0.enabled=true peer0.connected=1 peer0.paired=1 peer0.ready=1 peer0.connection=10 "
            "peer0.peerFlow.ackSeq=1 peer0.peerFlow.ackTarget=1 peer0.ackRequestId=0 "
            "peer1.id=B peer1.host=Beta peer1.address=192.0.2.2 peer1.channel=2 "
            "peer1.enabled=true peer1.connected=1 peer1.paired=1 peer1.ready=0 peer1.connection=20 "
            "peer1.peerFlow.ackSeq=1 peer1.peerFlow.ackTarget=2 peer1.ackRequestId=0 ";
        window.handleControlResponse("status", base);
        if (window.m_peerCardFrame->property("peerId") != "A" ||
            window.m_secondaryPeerCardFrame->property("peerId") != "B" ||
            window.m_peerCardStateLabel->text() != "CONNECTED" ||
            window.m_secondaryPeerCardStateLabel->text() != "CONNECTING" ||
            !window.m_connectedLabel->text().contains("1 of 2") ||
            window.m_secondaryPeerCardFrame->contextMenuPolicy() != Qt::CustomContextMenu ||
            window.m_secondaryPeerCardFrame->focusPolicy() != Qt::StrongFocus)
            throw std::runtime_error("peer cards borrowed selected-peer readiness or secondary is not interactive/accessible");
        if (window.m_peerPlacements.side("A") || window.m_peerPlacements.side("B"))
            throw std::runtime_error("two peers inherited a shared implicit/global placement");
        if (!window.applyPeerPlacementFor("A", 0, true) ||
            !window.applyPeerPlacementFor("B", 1, true) ||
            window.applyPeerPlacementFor("B", 0, true) ||
            window.m_peerPlacements.side("A") != 0 || window.m_peerPlacements.side("B") != 1 ||
            !window.m_placementLabel->text().contains("already assigned"))
            throw std::runtime_error("independent card placement silently overwrote a collision");
        if (!window.edgePeer(0) || window.edgePeer(0)->id != "A" ||
            !window.edgePeer(1) || window.edgePeer(1)->id != "B" || window.edgePeer(2))
            throw std::runtime_error("assigned edge routing used selected status peer or an unassigned fallback");
        window.handleControlResponse("status", base + "peer0.connected=0 peer0.ready=0 peer1.ready=1");
        if (window.edgePeer(0)->switchable() || window.edgePeer(0)->id != "A" ||
            !window.edgePeer(1)->switchable())
            throw std::runtime_error("offline assigned edge substituted a different ready peer");
        window.handleControlResponse("status", base + "peer1.ready=1");
        window.m_handoff = MainWindow::Handoff{"A", "10", "test-daemon", 77,
                                              window.m_peerPlacements.generation(), true};
        window.m_waitingForSwitchAck = true;
        window.handleControlResponse("status", base +
            "peer1.ready=1 peer1.peerFlow.ackSeq=2 peer1.ackRequestId=77");
        if (!window.m_waitingForSwitchAck)
            throw std::runtime_error("B's ACK completed A's physical handoff");
        window.handleControlResponse("status", base +
            "peer1.ready=1 peer1.peerFlow.ackSeq=2 peer1.ackRequestId=77 "
            "peer0.peerFlow.ackSeq=2 peer0.ackRequestId=76");
        if (!window.m_waitingForSwitchAck)
            throw std::runtime_error("wrong request ID completed a physical handoff");
        window.handleControlResponse("status", base +
            "peer1.ready=1 peer1.peerFlow.ackSeq=2 peer1.ackRequestId=77 "
            "peer0.peerFlow.ackSeq=3 peer0.ackRequestId=77");
        if (window.m_waitingForSwitchAck)
            throw std::runtime_error("matching peer/session/request ACK did not complete the handoff");
        window.m_logView->clear();
        const QString simultaneous = base +
            "peer1.ready=1 peer0.peerFlow.seq=1 peer0.peerFlow.direction=0 peer0.peerFlow.position=0.2 "
            "peer1.peerFlow.seq=1 peer1.peerFlow.direction=1 peer1.peerFlow.position=0.8";
        window.handleControlResponse("status", simultaneous);
        if (window.m_logView->toPlainText().count("Peer returned: no cursor warp attempted") != 1)
            throw std::runtime_error("B inherited A's cleared return authority within the same status snapshot");
        window.m_logView->clear();
        window.handleControlResponse("status", simultaneous + " peer0.peerFlow.seq=2 peer1.peerFlow.seq=2");
        if (window.m_logView->toPlainText().contains("Peer returned:"))
            throw std::runtime_error("ambiguous simultaneous returns without handoff provenance moved the cursor");
        auto reordered = base;
        reordered.replace("peer0.", "TEMP.").replace("peer1.", "peer0.").replace("TEMP.", "peer1.");
        window.handleControlResponse("status", reordered + "selectedPeerId=A peer0.ready=1");
        if (window.m_peerCardFrame->property("peerId") != "A" ||
            window.m_secondaryPeerCardFrame->property("peerId") != "B" ||
            window.m_peerPlacements.peerAt(0) != "A" || window.m_peerPlacements.peerAt(1) != "B")
            throw std::runtime_error("status reorder swapped card identity or independent edge assignments");
        window.m_handoff = MainWindow::Handoff{"A", "10", "test-daemon", 78,
                                              window.m_peerPlacements.generation(), true};
        window.m_waitingForSwitchAck = true;
        window.handleControlResponse("status", base + "peer0.connection=11 peer0.peerFlow.ackSeq=4 peer0.ackRequestId=78");
        if (window.m_handoff || window.m_waitingForSwitchAck)
            throw std::runtime_error("replacement connection retained stale in-flight handoff authority");
        window.handleControlResponse("status", "ok protocolVersion=2 capabilities=multi-peer daemonInstance=test-daemon "
            "peerCount=1 peer0.id=B peer0.host=Beta peer0.channel=2 peer0.connection=20 peer0.paired=1 "
            "peer0.connected=1 peer0.ready=1 peer0.enabled=true");
        if (window.m_secondaryPeerCardFrame->property("peerId") != "B" ||
            window.m_secondaryPeerCardFrame->isHidden() || !window.m_peerCardFrame->isHidden() ||
            window.m_peerPlacements.peerAt(1) != "B" || window.edgePeer(0))
            throw std::runtime_error("removing A moved B's widget identity or rerouted A's old edge");
        if (!window.findChildren<QTcpSocket*>().isEmpty() || window.m_portalDetector->isActive() ||
            window.m_portalClipboard->requested() || window.m_daemonManager->ownsDaemon())
            throw std::runtime_error("multi-peer routing tests accessed a daemon, device or real portal");
    }
    static void startupPermissionPolicy() {
        ClipboardStartupPolicy startup;
        if (startup.takeRequest(false, false) || startup.attempted() ||
            startup.takeRequest(true, true) || startup.attempted())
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
        if (!window.m_clipboardStartupCheck->isChecked() ||
            !window.m_settingsWindow->isAncestorOf(window.m_clipboardPortalButton) ||
            window.centralWidget()->isAncestorOf(window.m_clipboardPortalButton))
            throw std::runtime_error("clipboard startup defaults or settings-only retry controls changed");
        window.m_clipboardStartupCheck->setChecked(false);
        window.updateClipboardStartup();
        if (window.m_portalClipboard->requested() || window.m_clipboardStartup.attempted() ||
            QSettings().contains("clipboard/setupAtStartup"))
            throw std::runtime_error("edge-test-only mode requested permission or persisted startup preferences");
    }
    static void interfacePresentation() {
        MainWindow window(nullptr, true);
        if (QApplication::palette().color(QPalette::Active, QPalette::Window) != QColor("#12171b") ||
            contrast(QApplication::palette().color(QPalette::WindowText), QColor("#12171b")) < 4.5 ||
            contrast(QApplication::palette().color(QPalette::Disabled, QPalette::WindowText), QColor("#12171b")) < 4.5)
            throw std::runtime_error("native window decoration palette does not match the dark interface");
        if (window.windowFlags().testFlag(Qt::FramelessWindowHint) ||
            !window.windowFlags().testFlag(Qt::WindowCloseButtonHint) ||
            !window.windowFlags().testFlag(Qt::WindowMinMaxButtonsHint))
            throw std::runtime_error("frame styling removed native window controls");
        DaemonStatus status;
        status.connected = status.paired = true;
        status.ready = false;
        status.localChannel = 0;
        status.peer = {"DESKTOP-WITH-A-LONG-NAME", "192.0.2.1", 1, true, true};
        window.m_statusModel.accept(status);
        const QString reason = "Desktop approval denied — turn Flow off/on to retry";
        window.m_edgeLabel->setText(reason);
        window.updateStatusDisplay();
        if (window.m_connectedLabel->text().contains("routing") || window.m_edgeLabel->text() != reason)
            throw std::runtime_error("status display overstates readiness or hides the portal safety reason");
        status.ready = true;
        status.peers = {status.peer, {"SECOND-COMPUTER-WITH-A-LONG-NAME", "192.0.2.2", 2, true, false}};
        window.m_statusModel.accept(status);
        window.updateStatusDisplay();
        if (window.m_localCardDetailLabel->text() != "Channel 1" ||
            !window.m_peerCardDetailLabel->text().contains("Channel 2") ||
            !window.m_secondaryPeerCardDetailLabel->text().contains("Channel 3") ||
            window.m_flowChannelLabel->text() != "Local Channel 1" ||
            !window.m_flowChannelLabel->toolTip().contains("0"))
            throw std::runtime_error("Channel labels changed one-based numbering or hid the protocol value");
        if (window.m_secondaryPeerCardFrame->isHidden() || window.m_secondaryPeerCardStateLabel->text() != "OFFLINE · PAIRED" ||
            window.m_peerCardDetailLabel->isHidden() || !window.m_peerCardDetailLabel->text().contains("192.0.2.1"))
            throw std::runtime_error("three-computer presentation hides peer metadata or overstates second-peer connectivity");
        auto* clear = window.findChild<QPushButton*>("clearActivity");
        if (!clear) throw std::runtime_error("activity clear action missing");
        window.m_logView->append("Synthetic activity only");
        clear->click();
        if (!window.m_logView->document()->isEmpty()) throw std::runtime_error("clear activity did not clear the view");
        for (int i = 0; i < 1010; ++i) window.m_logView->append("Synthetic activity only");
        if (window.m_logView->document()->blockCount() > 1000)
            throw std::runtime_error("activity view is unbounded");
        auto* scroll = window.findChild<QScrollArea*>("contentScroll");
        if (!scroll) throw std::runtime_error("short-window scroll container missing");
        window.resize(820, 620);
        window.show();
        QApplication::processEvents();
        if (scroll->widget()->width() > scroll->viewport()->width() || scroll->verticalScrollBar()->maximum() <= 0)
            throw std::runtime_error("compact window clips content instead of scrolling vertically");
        auto* settingsPanel = window.findChild<QFrame*>("edgeControls");
        for (auto* button : window.centralWidget()->findChildren<QPushButton*>())
            if (button->text() == "Refresh") throw std::runtime_error("dashboard still exposes a manual refresh button");
        if (!settingsPanel || !window.m_settingsWindow->isAncestorOf(settingsPanel) ||
            window.centralWidget()->isAncestorOf(settingsPanel) ||
            !window.m_settingsWindow->isAncestorOf(window.m_inputDeviceCombo) ||
            !window.m_settingsWindow->isAncestorOf(window.m_flowKeyboardCombo) ||
            window.m_settingsButton->icon().isNull() || window.m_settingsButton->accessibleName().isEmpty())
            throw std::runtime_error("input settings were not moved into an accessible separate window");
        const auto settings = window.m_settingsWindow;
        window.m_settingsButton->click();
        QApplication::processEvents();
        if (!settings->isVisible() || settings->isModal()) throw std::runtime_error("settings window did not open non-modally");
        settings->close();
        window.m_settingsButton->click();
        QApplication::processEvents();
        if (window.m_settingsWindow != settings || window.findChildren<QDialog*>().size() != 1)
            throw std::runtime_error("reopening settings created duplicate controls/windows");
        auto* settingsScroll = window.findChild<QScrollArea*>("settingsScroll");
        settings->resize(settings->minimumWidth(), 360);
        QApplication::processEvents();
        if (!settingsScroll || settingsScroll->widget()->width() > settingsScroll->viewport()->width())
            throw std::runtime_error("compact settings window clips controls horizontally");
        settings->reject();
        if (!window.isVisible()) throw std::runtime_error("closing settings also closed the dashboard");
        for (auto* label : window.findChildren<QLabel*>("metricMeta")) {
            label->ensurePolished();
            if (contrast(label->palette().color(QPalette::WindowText), QColor("#1b2226")) < 4.5)
                throw std::runtime_error("secondary interface text lacks readable contrast");
        }
        window.hide();
        if (!window.findChildren<QTcpSocket*>().isEmpty() || window.m_daemonManager->ownsDaemon())
            throw std::runtime_error("presentation tests accessed the daemon");
    }
    static void statusAvailability() {
        MainWindow window(nullptr, true); // No daemon, portal, HID, or clipboard sync.
        TrayIcon tray(&window);
        auto* trayIcon = tray.findChild<QSystemTrayIcon*>();
        if (!trayIcon) throw std::runtime_error("tray icon missing");
        int notifications = 0;
        DaemonStatus lastNotification;
        QObject::connect(&window, &MainWindow::statusUpdated, &window,
                         [&](const DaemonStatus& status, const PeerTopology&) {
            ++notifications;
            lastNotification = status;
        });
        window.handleControlResponse("status", "ok connected=0 ready=0 paired=0 flowEnabled=1 flowChannel=0");
        if (!window.m_peerCardsContainer->isHidden() || !window.m_peerCardFrame->isHidden() ||
            window.m_localCardTitleLabel->text().isEmpty())
            throw std::runtime_error("an unpaired status displayed a placeholder peer card");
        const QString connected = "ok connected=1 ready=1 paired=1 flowEnabled=1 flowMouseLocal=1 "
            "peer=offline-test peerAddress=192.0.2.1 peerChannel=1 flowChannel=0 sessionKeyId=test "
            "sessionFrames=42 clipboardPending=1 clipboardId=synthetic clipboardFormat=file ";
        auto provisional = connected;
        provisional.replace("paired=1", "paired=0").replace("ready=1", "ready=0");
        window.handleControlResponse("status", provisional);
        if (window.m_connectedLabel->text() != "Pairing · waiting for peer confirmation" ||
            window.m_peerCardStateLabel->text() != "PAIRING" ||
            !window.m_enabledLabel->text().contains("may take over a minute") ||
            window.m_advertisingLabel->text() != "Pairing in progress")
            throw std::runtime_error("provisional pairing still looks like stopped discovery or a ready connection");
        auto offline = connected;
        offline.replace("connected=1", "connected=0").replace("ready=1", "ready=0")
               .replace("clipboardPending=1", "clipboardPending=0");
        window.handleControlResponse("status", offline);
        if (window.m_peerCardStateLabel->text() != "OFFLINE · PAIRED" ||
            window.m_connectedLabel->text() != "Peer offline · pairing saved" ||
            window.m_localCardStateLabel->text() != "THIS COMPUTER" ||
            window.m_peerCardsContainer->isHidden() ||
            window.m_statusLabel->text() != "Local service running" ||
            !window.m_connectionLineLeft->isHidden() || !window.m_connectionLineRight->isHidden() ||
            !trayIcon->toolTip().contains("offline (pairing saved)"))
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
            if (window.m_peerCardStateLabel->text() != "CONNECTED" ||
                !trayIcon->toolTip().contains("connected to") || window.m_connectionLineLeft->isHidden())
                throw std::runtime_error("reconnected peer did not recover live presentation");
            const auto before = notifications;
            window.m_pendingEnabledState = true;
            window.m_flowEnableInFlight = true;
            if (invalidResponse) window.handleControlResponse("status", "error synthetic invalid status");
            else window.handleDaemonStatusLoss(false); // Same entry point as the failed transport callback.
            if (notifications != before + 1 || lastNotification.daemonAvailable || lastNotification.connected ||
                lastNotification.ready || lastNotification.clipboard.pending || lastNotification.localMouse ||
                !lastNotification.paired || window.m_pendingEnabledState || window.m_flowEnableInFlight ||
                window.m_peerCardStateLabel->text() != "STATUS UNKNOWN" ||
                window.m_peerCardTitleLabel->text() != "offline-test" ||
                !window.m_peerCardDetailLabel->text().contains("192.0.2.1") ||
                window.m_clipboardLabel->text() != "Clipboard unavailable" ||
                !window.m_connectionLineLeft->isHidden() || window.m_flowToggleBtn->isEnabled() ||
                window.m_unpairBtn->isEnabled() || !trayIcon->toolTip().contains("peer status unknown"))
                throw std::runtime_error("lost/invalid daemon status left stale live facts or lost pairing metadata");
        }
        QApplication::processEvents();
        if (!preview.isEmpty() && !window.grab().save(preview + "/service-unavailable.png"))
            throw std::runtime_error("could not save unavailable-service preview");
        window.handleControlResponse("status", connected +
            "peerCount=2 peer0.host=offline-test peer0.address=192.0.2.1 peer0.connected=1 "
            "peer1.host=second peer1.address=192.0.2.2 peer1.connected=0");
        if (window.m_secondaryPeerCardStateLabel->text() != "OFFLINE · PAIRED")
            throw std::runtime_error("indexed secondary pairing was treated as connectivity");
        window.handleControlResponse("status", connected +
            "peerCount=2 peer0.host=offline-test peer0.connected=1 peer1.host=second peer1.connected=1");
        if (window.m_secondaryPeerCardStateLabel->text() != "CONNECTED")
            throw std::runtime_error("explicit indexed secondary connectivity was ignored");
        window.handleDaemonStatusLoss(false);
        if (window.m_secondaryPeerCardStateLabel->text() != "STATUS UNKNOWN")
            throw std::runtime_error("indexed secondary state remained live after service loss");
        if (!window.findChildren<QTcpSocket*>().isEmpty() || window.m_portalDetector->isActive())
            throw std::runtime_error("offline presentation tests accessed live services");
        window.m_logView->clear();
        window.onAdvertise(); // Test mode suppresses transport; the exact sent command is logged.
        if (!window.m_logView->toPlainText().contains("Sent: advertise ms 30000") ||
            window.m_logView->toPlainText().contains("30000 pair"))
            throw std::runtime_error("Connect still dispatches destructive force-pair advertising");
        window.handleControlResponse("status", "ok connected=0 paired=0 advertising=1 pairing=1 advertiseRemainingMs=30000");
        if (window.m_connectedLabel->text() != "Looking for a peer to pair with…" ||
            window.m_advertiseBtn->text() != "Searching…" || window.m_advertiseBtn->isEnabled() ||
            !window.m_peerCardsContainer->isHidden())
            throw std::runtime_error("Connect does not display its pending pairing search");
        MainWindow initiallyUnavailable(nullptr, true);
        initiallyUnavailable.handleControlResponse("status", "error no initial status");
        if (initiallyUnavailable.m_statusModel.hasStatus() || initiallyUnavailable.m_flowToggleBtn->isEnabled() ||
            initiallyUnavailable.m_peerCardStateLabel->text() != "STATUS UNKNOWN" ||
            !initiallyUnavailable.m_peerCardsContainer->isHidden())
            throw std::runtime_error("initial status failure invented peer connectivity or enabled stale controls");
    }
    static void spin(int ms) {
        QEventLoop loop;
        QTimer::singleShot(ms, &loop, &QEventLoop::quit);
        loop.exec();
    }
    static void handoffReconnectReusesPointerConsent() {
        if (!PortalEdgeDetector::compiledIn()) return;
        MainWindow window(nullptr, true); // No real daemon, portal, or device activity.
        window.m_usePortal = true;
        window.m_useClipboardPortal = false;
        const QString ready = "ok protocolVersion=2 capabilities=multi-peer daemonInstance=recovery-test "
            "peerCount=2 flowEnabled=1 "
            "peer0.id=return-A peer0.host=Alpha peer0.channel=1 peer0.paired=1 peer0.connected=1 peer0.ready=1 peer0.connection=10 "
            "peer1.id=return-B peer1.host=Beta peer1.channel=2 peer1.paired=1 peer1.connected=1 peer1.ready=1 peer1.connection=20 ";
        window.handleControlResponse("status", ready + "flowMouseLocal=1");
        window.applyPeerPlacementFor("return-A", EdgeDetector::Left, false);
        window.applyPeerPlacementFor("return-B", EdgeDetector::Right, false);
        window.m_edgeTestOnly = false;
        window.m_autoResumeTimer.stop();
        window.updateAutomaticEdges();
        spin(150);
        auto& portal = *window.m_portalDetector;
        const auto generation = PortalEdgeDetectorTestAccess::generation(portal);
        if (!PortalEdgeDetectorTestAccess::armed(portal))
            throw std::runtime_error("fake multi-peer portal did not arm");

        window.m_handoff = MainWindow::Handoff{"return-B", "20", "recovery-test", 42,
                                              window.m_peerPlacements.generation(), true};
        window.m_autoAway = window.m_waitingForSwitchAck = true;
        window.m_clipboardPeerId = "return-B";
        const auto recovered = ready + "peer1.connection=21 ";
        window.handleControlResponse("status", recovered + "flowMouseLocal=unknown peer1.ready=0");
        spin(100);
        if (window.m_handoff || window.m_waitingForSwitchAck || !window.m_clipboardPeerId.isEmpty() ||
            window.m_autoBlocked || !portal.isActive() || !portal.isSuspended() ||
            PortalEdgeDetectorTestAccess::armed(portal))
            throw std::runtime_error("reconnecting peer retained a stale handoff or revoked working consent");
        window.m_autoResumeTimer.stop();
        window.handleControlResponse("status", recovered + "flowMouseLocal=unknown");
        if (PortalEdgeDetectorTestAccess::armed(portal))
            throw std::runtime_error("peer reconnect authorized an edge without local mouse confirmation");
        window.handleControlResponse("status", recovered + "flowMouseLocal=1");
        spin(100);
        if (!PortalEdgeDetectorTestAccess::armed(portal) || !PortalEdgeDetectorTestAccess::guardPending(portal))
            throw std::runtime_error("confirmed local mouse did not start the no-switch guard");
        PortalEdgeDetectorTestAccess::helperEvent(portal, "TEST_GUARD\n");
        spin(1200);
        if (window.m_returnGuard || window.m_autoReturning || window.m_ownershipWait ||
            !PortalEdgeDetectorTestAccess::armed(portal) || PortalEdgeDetectorTestAccess::guardPending(portal) ||
            PortalEdgeDetectorTestAccess::generation(portal) != generation)
            throw std::runtime_error("post-reconnect guard did not rearm the original consent session");
        if (!window.findChildren<QTcpSocket*>().isEmpty() || window.m_daemonManager->ownsDaemon())
            throw std::runtime_error("reconnect recovery test accessed live Flow");
        window.m_edgeTestOnly = true;
    }
    static void delayedReturnOwnership() {
        if (!PortalEdgeDetector::compiledIn()) return;
        QSettings().setValue("edge/automaticSwitching", false); // Obsolete UI opt-in must not gate Flow anymore.
        MainWindow window(nullptr, true); // No constructor services or clipboard connection.
        window.m_edgeTestOnly = false;
        // The fake helper below has no desktop access. Intercept its confirmed
        // edges to model departure WITHOUT invoking any Flow/HID/control command.
        QObject::disconnect(window.m_portalDetector, &PortalEdgeDetector::edgeTriggered,
                            &window, &MainWindow::onEdgeTriggered);
        QObject::connect(window.m_portalDetector, &PortalEdgeDetector::edgeTriggered, &window, [&] {
            window.m_autoAway = window.m_waitingForSwitchAck = true;
        });
        const QString ready = "ok connected=1 ready=1 paired=1 flowEnabled=1 peerEnabled=true "
            "peer=offline-test peerAddress=192.0.2.1 peerChannel=1 flowChannel=0 sessionKeyId=test ";
        auto status = [&](unsigned sequence, const char* ownership) {
            window.handleControlResponse("status", ready + QString("peerFlow.seq=%1 peerFlow.direction=0 "
                "peerFlow.position=0.5 flowMouseLocal=%2").arg(sequence).arg(ownership));
        };
        status(1, "1");
        spin(100);
        const auto generation = PortalEdgeDetectorTestAccess::generation(*window.m_portalDetector);
        if (!PortalEdgeDetectorTestAccess::armed(*window.m_portalDetector))
            throw std::runtime_error("fake automatic helper did not arm");
        window.openSettings();
        spin(30);
        window.m_settingsWindow->close();
        if (!window.m_portalDetector->isActive() ||
            PortalEdgeDetectorTestAccess::generation(*window.m_portalDetector) != generation)
            throw std::runtime_error("opening/closing settings interrupted automatic edges");
        for (unsigned sequence : {2u, 5u}) {
            PortalEdgeDetectorTestAccess::helperEvent(*window.m_portalDetector, "TEST_EDGE\n");
            spin(50);
            status(sequence - 1, "unknown"); // Expected while away, not a failure.
            status(sequence, "unknown"); // Return arrives before asynchronous HID observation.
            // Another peer InitiateFlow can arrive before ChangeHost/ownership
            // settles. This is a new notification sequence, not the same status
            // snapshot repeated by polling. It must not erase the active return.
            status(++sequence, "unknown");
            if (!window.m_autoReturning || !window.m_returnGuard || window.m_autoBlocked ||
                !window.m_portalDetector->isActive())
                throw std::runtime_error("repeated peer return erased the in-progress guarded return");
            spin(1200); // Exceed the existing one-second return delay.
            status(sequence, "0");
            if (window.m_autoBlocked || !window.m_portalDetector->isActive() ||
                PortalEdgeDetectorTestAccess::armed(*window.m_portalDetector))
                throw std::runtime_error("delayed return ownership closed consent or resumed without confirmation");
            status(sequence, "1");
            spin(100);
            if (!PortalEdgeDetectorTestAccess::armed(*window.m_portalDetector) ||
                !PortalEdgeDetectorTestAccess::guardPending(*window.m_portalDetector) ||
                PortalEdgeDetectorTestAccess::generation(*window.m_portalDetector) != generation)
                throw std::runtime_error("confirmed return did not reuse consent with a return guard");
            // A single positive HID observation need not be the end of return
            // churn: reproduce live loss after Enable, before the guard fires.
            status(++sequence, "unknown"); // Repeat again with the no-switch guard already armed.
            spin(50);
            if (window.m_autoBlocked || !window.m_portalDetector->isActive() ||
                !window.m_portalDetector->isSuspended() ||
                PortalEdgeDetectorTestAccess::armed(*window.m_portalDetector))
                throw std::runtime_error("ownership gap did not disable capture while retaining consent");
            spin(1200);
            if (window.m_autoBlocked || PortalEdgeDetectorTestAccess::armed(*window.m_portalDetector))
                throw std::runtime_error("ownership gap resumed capture without mouse confirmation");
            status(sequence, "1");
            spin(100);
            if (!PortalEdgeDetectorTestAccess::guardPending(*window.m_portalDetector) ||
                !window.m_ownershipWait)
                throw std::runtime_error("ownership recovery did not request a fresh no-switch guard");
            PortalEdgeDetectorTestAccess::helperEvent(*window.m_portalDetector, "TEST_GUARD\n");
            spin(1200);
            if (!PortalEdgeDetectorTestAccess::armed(*window.m_portalDetector) || window.m_returnGuard)
                throw std::runtime_error("guard did not automatically rearm for the next departure");
        }
        // Missing ownership while idle keeps consent, not enabled capture.
        status(7, "unknown");
        spin(100);
        if (window.m_autoBlocked || !window.m_ownershipWait ||
            !window.m_portalDetector->isSuspended() ||
            PortalEdgeDetectorTestAccess::armed(*window.m_portalDetector))
            throw std::runtime_error("idle ownership loss closed consent or left capture armed");
        // Repeated unavailable/positively remote readings cannot rearm.
        status(7, "unknown");
        status(7, "0");
        spin(1200);
        if (PortalEdgeDetectorTestAccess::armed(*window.m_portalDetector))
            throw std::runtime_error("remote/unavailable mouse authorized capture");
        status(7, "1");
        spin(100);
        if (!PortalEdgeDetectorTestAccess::guardPending(*window.m_portalDetector) ||
            !window.m_ownershipWait || window.m_autoBlocked)
            throw std::runtime_error("idle ownership recovery skipped its no-switch guard");
        PortalEdgeDetectorTestAccess::helperEvent(*window.m_portalDetector, "TEST_GUARD\n");
        spin(1200);
        if (window.m_ownershipWait || !PortalEdgeDetectorTestAccess::armed(*window.m_portalDetector) ||
            PortalEdgeDetectorTestAccess::generation(*window.m_portalDetector) != generation)
            throw std::runtime_error("ownership recovery failed to reuse the original consent");
        // Revocation/safety pauses still latch and must never auto-retry.
        window.pauseAutomaticEdges("synthetic revoked permission");
        const auto stoppedGeneration = PortalEdgeDetectorTestAccess::generation(*window.m_portalDetector);
        status(8, "1");
        spin(1200);
        if (!window.m_autoBlocked || window.m_portalDetector->isActive() ||
            PortalEdgeDetectorTestAccess::generation(*window.m_portalDetector) != stoppedGeneration)
            throw std::runtime_error("real permission loss retried automatically");
        if (!window.findChildren<QTcpSocket*>().isEmpty() || window.m_daemonManager->ownsDaemon())
            throw std::runtime_error("return policy test accessed the daemon");
        window.m_edgeTestOnly = true;
    }
    static double contrast(const QColor& foreground, const QColor& background) {
        auto luminance = [](const QColor& color) {
            auto linear = [](double value) { return value <= .04045 ? value / 12.92 : std::pow((value + .055) / 1.055, 2.4); };
            return .2126 * linear(color.redF()) + .7152 * linear(color.greenF()) + .0722 * linear(color.blueF());
        };
        const auto a = luminance(foreground), b = luminance(background);
        return (std::max(a, b) + .05) / (std::min(a, b) + .05);
    }
    static void readableControls(MainWindow& window) {
        window.ensurePolished();
        for (auto* control : {static_cast<QWidget*>(window.m_flowToggleBtn),
                              static_cast<QWidget*>(window.m_continuousEdgeTest)}) {
            control->ensurePolished();
            if (contrast(control->palette().color(QPalette::Active, QPalette::WindowText), QColor("#1a1c1b")) < 4.5 ||
                contrast(control->palette().color(QPalette::Disabled, QPalette::WindowText), QColor("#1a1c1b")) < 4.5)
                throw std::runtime_error("edge option labels lack readable enabled/disabled contrast");
        }
        for (auto* picker : {window.m_edgeBackendCombo, window.m_inputDeviceCombo, window.m_flowKeyboardCombo}) {
            picker->ensurePolished();
            if (contrast(picker->palette().color(QPalette::Active, QPalette::Text), QColor("#202523")) < 4.5)
                throw std::runtime_error("picker text lacks readable dark-theme contrast");
        }
        auto* toggle = window.m_continuousEdgeTest;
        const bool wasEnabled = toggle->isEnabled();
        toggle->setEnabled(true);
        toggle->resize(toggle->sizeHint());
        const bool checked = toggle->isChecked();
        const QPointF point(toggle->width() - 2, toggle->height() / 2);
        QMouseEvent press(QEvent::MouseButtonPress, point, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QMouseEvent release(QEvent::MouseButtonRelease, point, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(toggle, &press); QApplication::sendEvent(toggle, &release);
        if (toggle->isChecked() == checked) throw std::runtime_error("full toggle label is not clickable");
        QKeyEvent spaceDown(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier);
        QKeyEvent spaceUp(QEvent::KeyRelease, Qt::Key_Space, Qt::NoModifier);
        QApplication::sendEvent(toggle, &spaceDown); QApplication::sendEvent(toggle, &spaceUp);
        if (toggle->isChecked() != checked) throw std::runtime_error("toggle keyboard activation changed");
        toggle->setEnabled(wasEnabled);
        const auto preview = qEnvironmentVariable("FLOW_UI_SCREENSHOT_DIR");
        if (preview.isEmpty()) return;
        // Offscreen-only visual review: no normal-mode constructor/services,
        // devices, portal, daemon, clipboard sync or persisted settings.
        window.m_portalArmButton->hide();
        window.m_continuousEdgeTest->hide();
        DaemonStatus status;
        status.connected = status.ready = status.paired = true;
        status.localChannel = 0;
        status.peer = {"DESKTOP-WORKSTATION", "192.0.2.1", 1, true, true};
        status.sessionFrames = 73;
        window.m_statusModel.accept(status);
        window.updateStatusDisplay();
        window.m_statusLabel->setText("Preview");
        window.m_subtitleLabel->setText("Your computers, connected.");
        window.m_daemonStatusLabel->setText("Running · managed externally");
        window.m_daemonToggleBtn->setText("External");
        window.m_edgeLabel->setText("Desktop approval ready · automatic edge armed");
        window.m_flowToggleBtn->setEnabled(true);
        {
            const QSignalBlocker mouse(window.m_inputDeviceCombo), keyboard(window.m_flowKeyboardCombo);
            window.m_inputDeviceCombo->addItem("Logitech MX Master 3", QString());
            window.m_inputDeviceCombo->setCurrentIndex(1);
            window.m_flowKeyboardCombo->addItem("Logitech MX Keys", QString());
            window.m_flowKeyboardCombo->setCurrentIndex(1);
        }
        window.resize(1040, 960);
        window.show();
        QApplication::processEvents();
        if (!QDir().mkpath(preview) || !window.grab().save(preview + "/edge-controls.png"))
            throw std::runtime_error("could not save offscreen controls preview");
        window.openSettings();
        QApplication::processEvents();
        if (!window.m_settingsWindow->grab().save(preview + "/settings.png"))
            throw std::runtime_error("could not save settings window preview");
        window.m_settingsWindow->close();
        window.resize(820, 620);
        QApplication::processEvents();
        if (!window.grab().save(preview + "/compact.png")) throw std::runtime_error("could not save compact preview");
        status.peers = {status.peer, {"SECOND-WINDOWS-COMPUTER", "192.0.2.2", 2, true, false}};
        window.m_statusModel.accept(status);
        window.updateStatusDisplay();
        window.m_flowToggleBtn->setEnabled(true);
        window.resize(1040, 1160);
        QApplication::processEvents();
        if (!window.grab().save(preview + "/three-computers.png")) throw std::runtime_error("could not save three-computer preview");
        status = {};
        status.localChannel = 0;
        window.m_statusModel.accept(status);
        window.updateStatusDisplay();
        window.m_edgeLabel->setText("Desktop approval ready · waiting for a paired peer");
        window.resize(1040, 960);
        QApplication::processEvents();
        if (!window.grab().save(preview + "/unpaired.png")) throw std::runtime_error("could not save unpaired preview");
        window.hide();
        window.m_flowToggleBtn->setEnabled(false);
        window.updateEdgeControlVisibility();
    }
    static void exerciseDisabledOperations(MainWindow& window) {
        const auto generation = PortalEdgeDetectorTestAccess::generation(*window.m_portalDetector);
        window.applyPeerPlacement(std::nullopt, false);
        window.applyPeerPlacement(std::nullopt, false);
        if (PortalEdgeDetectorTestAccess::generation(*window.m_portalDetector) != generation)
            throw std::runtime_error("unchanged automatic placement cancelled portal session");
        window.onAdvertise(); window.onScan(); window.onUnpair();
        window.onEnable(); window.onDisable(); window.onPeerEnable(); window.onPeerDisable();
        window.sendControlCommand("switch direction=1 pos=0.5\n");
        // Even programmatically checking a disabled control must not override
        // the dedicated no-switch mode's command gate.
        window.m_flowToggleBtn->setChecked(true);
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
        return window.m_edgeTestOnly && !window.m_pollTimer->isActive()
            && !window.m_daemonManager->ownsDaemon() && !window.m_portalDetector->isActive();
    }
    static void flowPolicy() {
        QSettings settings;
        settings.setValue("edge/automaticSwitching", false);
        MainWindow window(nullptr, true); // No daemon/clipboard/device startup, ever.
        if (window.m_portalDetector->isActive()) throw std::runtime_error("test-only mode started automatic edges");
        window.m_edgeTestOnly = false; // Exercise normal policy without constructor services.
        window.updateEdgeControlVisibility();
        if (!window.m_portalArmButton->isHidden() || !window.m_continuousEdgeTest->isHidden() ||
            window.findChild<QCheckBox*>("allowEdgeSwitching") || window.findChild<QCheckBox*>("automaticEdgeSwitching"))
            throw std::runtime_error("normal UI still has separate edge-switching controls");
        const QString ready = "ok connected=1 ready=1 paired=1 flowEnabled=1 peerEnabled=true "
                              "peer=offline-test peerAddress=192.0.2.1 peerChannel=1 flowChannel=0 sessionKeyId=test ";
        const auto off = QString(ready).replace("flowEnabled=1", "flowEnabled=0");
        const auto startupOff = QString(off).replace("connected=1", "connected=0").replace("ready=1", "ready=0")
                                           .replace("sessionKeyId=test", "sessionKeyId=");
        window.handleControlResponse("status", startupOff + "flowMouseLocal=1");
        if (window.m_portalDetector->isActive()) throw std::runtime_error("Flow-off requested desktop approval");
        window.handleControlResponse("status", "ok connected=0 ready=0 paired=0 peer= "
            "peerAddress= peerChannel=unknown flowChannel=0 flowEnabled=1 flowMouseLocal=unknown");
        spin(100);
        if (window.m_portalDetector->isActive() != PortalEdgeDetector::compiledIn())
            throw std::runtime_error("Flow-on startup did not request desktop approval before mouse activity");
        for (const auto* ownership : {"flowMouseLocal=unknown", "flowMouseLocal=0"}) {
            window.handleControlResponse("status", ready + ownership);
            if (PortalEdgeDetectorTestAccess::armed(*window.m_portalDetector))
                throw std::runtime_error("startup approval enabled capture without verified local ownership");
        }
        // A peer may return the mouse while approval is still only prepared,
        // without a departure initiated by this freshly started GUI instance.
        window.positionCursorFromPeerFlow(0, .5);
        spin(1200);
        window.handleControlResponse("status", ready + "flowMouseLocal=1");
        spin(100);
        if (window.m_autoBlocked) throw std::runtime_error("initial readiness transition blocked automatic arming");
        if (PortalEdgeDetector::compiledIn() && !window.m_portalDetector->isActive())
            throw std::runtime_error("ready local mouse did not auto-arm");
        if (!PortalEdgeDetector::compiledIn()) {
            window.m_edgeTestOnly = true;
            return;
        }
        window.handleControlResponse("status", ready + "flowMouseLocal=unknown");
        if (window.m_autoBlocked || !window.m_portalDetector->isSuspended() ||
            !window.m_ownershipWait || !window.m_returnGuard)
            throw std::runtime_error("startup peer return lost its guarded ownership-gap handling");
        window.pauseAutomaticEdges("synthetic permission loss");
        const auto generation = PortalEdgeDetectorTestAccess::generation(*window.m_portalDetector);
        window.updateAutomaticEdges();
        window.positionCursorFromPeerFlow(0, .5);
        window.updateAutomaticEdges();
        if (!window.m_autoBlocked || window.m_portalDetector->isActive() ||
            PortalEdgeDetectorTestAccess::generation(*window.m_portalDetector) != generation)
            throw std::runtime_error("return or status retried after permission/session loss");
        window.handleControlResponse("status", off + "flowMouseLocal=1");
        window.m_flowEnableInFlight = true; // Simulate the GUI request, without opening a control socket.
        window.m_pendingEnabledState = true;
        window.handleControlResponse("status", ready + "flowMouseLocal=1");
        if (window.m_portalDetector->isActive()) throw std::runtime_error("unacknowledged Flow-on retried desktop approval");
        window.handleControlResponse("service-enable", "ok");
        window.handleControlResponse("status", off + "flowMouseLocal=1"); // An older status poll can race the enable reply.
        if (window.m_autoBlocked) throw std::runtime_error("stale Flow-off status canceled an acknowledged enable retry");
        window.handleControlResponse("status", ready + "flowMouseLocal=1");
        spin(1200);
        if (window.m_autoBlocked || !PortalEdgeDetectorTestAccess::armed(*window.m_portalDetector) ||
            !PortalEdgeDetectorTestAccess::guardPending(*window.m_portalDetector))
            throw std::runtime_error("main Flow off/on failed to retry with a safety guard");
        window.m_pendingEnabledState = false; // Disable must close capture before the daemon status changes.
        window.updateAutomaticEdges();
        if (window.m_portalDetector->isActive()) throw std::runtime_error("pending Flow-off left portal edges active");
        window.m_flowEnableInFlight = true;
        window.handleControlResponse("service-enable", "error synthetic failure");
        window.handleControlResponse("status", ready + "flowMouseLocal=1");
        if (!window.m_autoBlocked || window.m_flowEnableInFlight || window.m_portalDetector->isActive())
            throw std::runtime_error("failed Flow enable retried automatic edges");
        if (QSettings().value("edge/automaticSwitching").toBool())
            throw std::runtime_error("obsolete GUI setting was rewritten instead of using daemon Flow state");
        if (!window.findChildren<QTcpSocket*>().isEmpty()) throw std::runtime_error("Flow policy test opened daemon sockets");
        window.m_edgeTestOnly = true;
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
                std::cout << ",\"configuration\":\"" << configuration << "\",\"barrierId\":"
                          << configuration * 4 + barrierSide + 1;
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
            if (size <= 0) { helper.quit(); return; }
            input.append(bytes, int(size));
            while (input.contains('\n')) {
                const auto end = input.indexOf('\n');
                const auto command = input.left(end);
                input.remove(0, end + 1);
                if (command == "CANCEL") helper.quit();
                else if (command == "PAUSE") output("paused");
                else if (command.startsWith("CONFIG ")) {
                    const auto parts = command.split(' ');
                    if (parts.size() != 3) { helper.exit(1); return; }
                    configuration = parts[1].toUInt();
                    if (parts[2] != "-") barrierSide = parts[2].split(',').front().toUInt();
                    output("configured");
                }
                else if (command == "TEST_EDGE")
                    std::cout << "{\"event\":\"edge\",\"side\":1,\"position\":0.5}\n" << std::flush;
                else if (command == "TEST_GUARD") output("guarded");
                else output("armed");
            }
        });
        output(helper.arguments().contains("prepare") ? "ready" : "armed");
        return helper.exec();
    }
    QApplication app(argc, argv);
    QApplication::setQuitOnLastWindowClosed(false);
    QTemporaryDir config;
    if (!config.isValid()) return 1;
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
        if (!Access::isolated(window)) throw std::runtime_error("test-only mode started daemon/portal/polling");
        for (auto* process : window.findChildren<QProcess*>())
            if (process->state() != QProcess::NotRunning) throw std::runtime_error("test mode launched a CLI job");
        if (!window.findChildren<QTcpSocket*>().isEmpty()) throw std::runtime_error("test mode created control sockets");
        const QSettings settings;
        if (settings.contains("flow/peerPlacement")) throw std::runtime_error("test mode persisted peer placement");
    } catch (const std::exception& error) {
        std::cerr << "UI edge test mode: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
