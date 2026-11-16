#pragma once

#include "logi/flow/ui/DaemonManager.hpp"
#include "logi/flow/ui/DaemonStatusModel.hpp"
#include "logi/flow/ui/ClipboardStartupPolicy.hpp"
#include "logi/flow/ui/PeerPlacement.hpp"

#include <QBoxLayout>
#include <QByteArray>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QFrame>
#include <QLabel>
#include <QMainWindow>
#include <QPushButton>
#include <QTextEdit>
#include <QTimer>
#include <QGridLayout>
#include <QSet>

#include <optional>
#include <vector>

namespace logi::flow::ui {

// Apply before the first native window is created so Qt decorations match the UI.
void applyDarkWindowPalette();

class TrayIcon;
class EdgeDetector;
class DaemonControlClient;
class ClipboardController;
class PortalEdgeDetector;
class PortalClipboard;

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(QWidget* parent = nullptr, bool edgeTestOnly = false);
    ~MainWindow() override;

    // Public for TrayIcon — one-shot command to daemon
    void sendControlCommand(const QString& command);

signals:
    void statusUpdated(const DaemonStatus& status, const PeerTopology& topology);

public slots:
    void onAdvertise();
    void onScan();
    void onUnpair();
    void onEnable();
    void onDisable();
    void onPeerEnable();
    void onPeerDisable();

private slots:
    void onPollStatus();
    void onEdgeTriggered(int side, int direction, double pos);
    void onEdgeDetectorError(const QString& message);
    void onEdgeDetectorStatus(const QString& message);
    void onInputDeviceChanged(int index);
    void onDaemonReachable(bool reachable);
    void onDaemonStarted();
    void onDaemonStopped();
    void onDaemonError(const QString& message);
    void onHidDevicesEnumerated(const QVector<DaemonManager::HidDevice>& devices);
    void onConfiguredDevicesEnumerated(const QString& flowMousePath, const QString& keyboardPath);
    void onDeviceCommandFinished(const QString& action, const QString& kind, const QString& path, bool success,
                                 const QString& output);
    void onFlowKeyboardChanged(int index);

private:
    void setupUi();
    void openSettings();
    void updateStatusDisplay();
    void handleControlResponse(const QString& command, const QString& response);
    void handleDaemonStatusLoss(bool invalidResponse);
    std::optional<int> resolvedPeerPlacementSide() const;
    void applyPeerPlacement(std::optional<int> side, bool persist);
    void loadPeerPlacementPreference();
    void populateInputDeviceCombo();
    void populateFlowDeviceCombos();
    void refreshHidDevices();
    void updateDaemonStatusDisplay();
    void updatePeerDragFeedback(const QPoint& globalPos);
    void endPeerDragFeedback();
    void positionCursorFromPeerFlow(int direction, double pos, std::optional<int> sourceSide = std::nullopt);
    void syncPeerPlacements();
    bool applyPeerPlacementFor(const QString& peerId, std::optional<int> side, bool persist);
    void updateMultiPeerPlacementHint();
    void updateMultiPeerCards();
    void peerCommand(const QString& command, const QString& peerId);
    void addComputer();
    const PeerStatus* edgePeer(int side) const;
    void beginPeerHandoff(const PeerStatus& peer, int direction, double position);
    bool matchesHandoffCommand(const QString& command) const;
    void configureEdgeBackend();
    void updateEdgeControlVisibility();
    void retryAutomaticEdges();
    void updateAutomaticEdges();
    void updateClipboardStartup();
    void pauseAutomaticEdges(const QString& reason);
    void recoverMultiPeerHandoff(const QString& reason);

    QLabel* m_titleLabel = nullptr;
    QLabel* m_subtitleLabel = nullptr;
    QLabel* m_statusLabel = nullptr;
    QLabel* m_connectedLabel = nullptr;
    QLabel* m_flowChannelLabel = nullptr;
    QLabel* m_sessionFramesLabel = nullptr;
    QLabel* m_advertisingLabel = nullptr;
    QLabel* m_enabledLabel = nullptr;
    QLabel* m_edgeLabel = nullptr;
    QLabel* m_placementLabel = nullptr;
    QLabel* m_clipboardLabel = nullptr;
    QPushButton* m_clipboardPortalButton = nullptr;
    QCheckBox* m_clipboardStartupCheck = nullptr;
    ClipboardStartupPolicy m_clipboardStartup;
    PortalClipboard* m_portalClipboard = nullptr;
    bool m_useClipboardPortal = false;
    QLabel* m_peerCardTitleLabel = nullptr;
    QLabel* m_peerCardDetailLabel = nullptr;
    QLabel* m_peerCardStateLabel = nullptr;
    QFrame* m_peerCardFrame = nullptr;
    QLabel* m_secondaryPeerCardTitleLabel = nullptr;
    QLabel* m_secondaryPeerCardDetailLabel = nullptr;
    QLabel* m_secondaryPeerCardStateLabel = nullptr;
    QFrame* m_secondaryPeerCardFrame = nullptr;
    QFrame* m_peerCardsContainer = nullptr;
    QBoxLayout* m_peerCardsLayout = nullptr;
    QFrame* m_peerCardPlaceholder = nullptr;
    QLabel* m_localCardTitleLabel = nullptr;
    QLabel* m_localCardDetailLabel = nullptr;
    QLabel* m_localCardStateLabel = nullptr;
    QFrame* m_localCardFrame = nullptr;
    QFrame* m_connectionWidget = nullptr;
    QBoxLayout* m_topologyClusterLayout = nullptr;
    QGridLayout* m_multiPeerLayout = nullptr;
    bool m_multiPeerLayoutActive = false;
    QBoxLayout* m_connectionBridgeLayout = nullptr;
    QFrame* m_connectionLineLeft = nullptr;
    QFrame* m_connectionLineRight = nullptr;
    QLabel* m_dragGhostLabel = nullptr;
    QTextEdit* m_logView = nullptr;
    QCheckBox* m_flowToggleBtn = nullptr;
    QPushButton* m_advertiseBtn = nullptr;
    QPushButton* m_settingsButton = nullptr;
    QDialog* m_settingsWindow = nullptr;
    QPushButton* m_unpairBtn = nullptr;
    QComboBox* m_inputDeviceCombo = nullptr;
    QComboBox* m_edgeBackendCombo = nullptr;
    QPushButton* m_portalArmButton = nullptr;
    QCheckBox* m_continuousEdgeTest = nullptr;
    QTimer m_testResumeTimer;
    unsigned m_testEdges = 0;
    bool m_testReturnGuard = false;
    bool m_testGuardSeen = false;
    QTimer m_autoResumeTimer;
    bool m_autoBlocked = false;
    bool m_autoAway = false;
    bool m_autoReturning = false; // Until the no-switch guard completes AND local mouse ownership is confirmed.
    bool m_ownershipWait = false; // Consent retained, but capture/switching blocked until recovery + guard.
    bool m_returnGuard = false;
    bool m_usePortal = false;
    bool m_edgeTestOnly = false;

    QComboBox* m_flowKeyboardCombo = nullptr;
    QPushButton* m_refreshDevicesBtn = nullptr;
    QLabel* m_daemonStatusLabel = nullptr;
    QPushButton* m_daemonToggleBtn = nullptr;

    DaemonManager* m_daemonManager = nullptr;
    DaemonControlClient* m_controlClient = nullptr;
    ClipboardController* m_clipboardController = nullptr;
    bool m_daemonAutoStarted = false;
    bool m_restartManagedDaemonAfterMouseChange = false;
    QVector<DaemonManager::HidDevice> m_hidDevices;
    bool m_flowKeyboardComboReady = false;
    QString m_configuredFlowDevicePath;
    QString m_configuredKeyboardDevicePath;
    QString m_selectedInputDevicePath;

    QTimer* m_pollTimer = nullptr;
    bool m_statusPollInFlight = false;
    bool m_daemonConnected = false;
    DaemonStatusModel m_statusModel;
    std::optional<bool> m_pendingEnabledState;
    bool m_waitingForSwitchAck = false;
    bool m_flowEnableInFlight = false;
    QPushButton* m_retryEdgesButton = nullptr;
    bool m_dragPreviewActive = false;
    std::optional<int> m_appliedPeerPlacementSide;
    std::optional<int> m_dropHighlightSide;
    QPoint m_dragGrabOffset;
    std::optional<int> m_userPeerPlacementSide;
    std::optional<int> m_peerPlacementDirection;
    PeerPlacements m_peerPlacements;
    QSet<QString> m_loadedPeerPlacements;
    QMap<QString, int> m_peerCardSlots; // Widget ownership is stable across reorder/selection/removal of the other peer.
    QString m_dragPeerId;
    QString m_peerPlacementNotice;
    struct Handoff {
        QString peerId, connection, daemonInstance;
        quint64 request = 0, layout = 0;
        bool switchSent = false;
    };
    std::optional<Handoff> m_handoff;
    quint64 m_nextHandoffRequest = 0;
    QTimer m_handoffLimit;
    QString m_clipboardPeerId, m_clipboardConnection, m_clipboardDaemon;

    EdgeDetector* m_edgeDetector = nullptr;
    PortalEdgeDetector* m_portalDetector = nullptr;

    friend class TrayIcon;
    friend struct MainWindowEdgeTestAccess;
};

}  // namespace logi::flow::ui
