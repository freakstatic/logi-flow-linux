#pragma once

#include "logi/flow/ui/DaemonManager.hpp"
#include "logi/flow/ui/ClipboardUtils.hpp"

#include <QBoxLayout>
#include <QByteArray>
#include <QCheckBox>
#include <QComboBox>
#include <QFrame>
#include <QLabel>
#include <QMainWindow>
#include <QPushButton>
#include <QTextEdit>
#include <QTemporaryDir>
#include <QTimer>

#include <memory>
#include <optional>
#include <vector>

namespace logi::flow::ui {

class TrayIcon;
class EdgeDetector;

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;

    // Public for TrayIcon — one-shot command to daemon
    void sendControlCommand(const QString& command, quint64 uploadToken = 0,
                            const QList<QUrl>& uploadUrls = {});

signals:
    void statusUpdated(bool connected, const QString& peer, const QString& statusLine);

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
    void onClipboardChanged();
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
    struct PeerCardStatus {
        QString hostName;
        QString address;
        QString channel;
        bool enabled = true;
        bool connected = false;
    };

    void setupUi();
    void updateStatusDisplay();
    void handleControlResponse(const QString& command, const QString& response);
    void handleClipboardControlResponse(const QString& command, const QString& response);
    void requestNextClipboardChunk();
    void finishRemoteTextClipboard();
    void finishRemoteFileClipboard();
    void resetRemoteClipboardTransfer();
    void pruneReceivedClipboardDirectories();
    std::optional<int> expectedEdgeSide() const;
    std::optional<int> expectedEdgeDirection() const;
    std::optional<int> resolvedPeerPlacementSide() const;
    void applyPeerPlacement(std::optional<int> side, bool persist);
    void loadPeerPlacementPreference();
    void populateInputDeviceCombo();
    void populateFlowDeviceCombos();
    void refreshHidDevices();
    void updateDaemonStatusDisplay();
    void updatePeerDragFeedback(const QPoint& globalPos);
    void endPeerDragFeedback();
    void positionCursorFromPeerFlow(int direction, double pos);

    QLabel* m_titleLabel = nullptr;
    QLabel* m_subtitleLabel = nullptr;
    QLabel* m_statusLabel = nullptr;
    QLabel* m_connectedLabel = nullptr;
    QLabel* m_flowChannelLabel = nullptr;
    QLabel* m_sessionFramesLabel = nullptr;
    QLabel* m_advertisingLabel = nullptr;
    QLabel* m_enabledLabel = nullptr;
    QLabel* m_edgeLabel = nullptr;
    QLabel* m_clipboardLabel = nullptr;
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
    QBoxLayout* m_connectionBridgeLayout = nullptr;
    QFrame* m_connectionLineLeft = nullptr;
    QFrame* m_connectionLineRight = nullptr;
    QLabel* m_dragGhostLabel = nullptr;
    QTextEdit* m_logView = nullptr;
    QCheckBox* m_flowToggleBtn = nullptr;
    QPushButton* m_advertiseBtn = nullptr;
    QPushButton* m_scanBtn = nullptr;
    QPushButton* m_unpairBtn = nullptr;
    QComboBox* m_inputDeviceCombo = nullptr;

    QComboBox* m_flowKeyboardCombo = nullptr;
    QPushButton* m_refreshDevicesBtn = nullptr;
    QLabel* m_daemonStatusLabel = nullptr;
    QPushButton* m_daemonToggleBtn = nullptr;

    DaemonManager* m_daemonManager = nullptr;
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
    QString m_statusResponse;

    bool m_flowConnected = false;
    bool m_flowPaired = false;
    bool m_advertising = false;
    bool m_clipboardPending = false;
    int m_advertiseRemainingMs = 0;
    QString m_peerHostName;
    QString m_peerAddress;
    QString m_peerChannel;
    std::vector<PeerCardStatus> m_knownPeers;
    bool m_enabled = true;
    bool m_peerEnabled = true;
    std::optional<bool> m_pendingEnabledState;
    QString m_flowChannel;
    int m_sessionFrames = 0;
    QString m_sessionKeyId;
    quint64 m_lastPeerFlowSeq = 0;
    quint64 m_lastLocalFlowAckSeq = 0;
    bool m_seenStatus = false;
    bool m_waitingForSwitchAck = false;
    bool m_dragPreviewActive = false;
    bool m_applyingRemoteClipboard = false;
    ClipboardTransferState m_clipboardState;
    bool m_clipboardUploadInFlight = false;
    bool m_clipboardUploadQueued = false;
    QString m_pendingStatusClipboardId;
    QString m_clipboardTransferId;
    QString m_clipboardTransferFormat;
    QByteArray m_clipboardTransferData;
    int m_clipboardTransferOffset = 0;
    QVector<ReceivedClipboardFile> m_clipboardTransferFiles;
    int m_clipboardTransferFileIndex = 0;
    int m_clipboardTransferFileOffset = 0;
    std::optional<int> m_appliedPeerPlacementSide;
    std::optional<int> m_dropHighlightSide;
    QPoint m_dragGrabOffset;
    std::optional<int> m_userPeerPlacementSide;
    std::optional<int> m_peerPlacementDirection;
    QList<QUrl> m_currentClipboardUrls;
    QList<QUrl> m_advertisedClipboardUrls;
    std::vector<std::unique_ptr<QTemporaryDir>> m_receivedClipboardDirs;

    EdgeDetector* m_edgeDetector = nullptr;

    friend class TrayIcon;
};

}  // namespace logi::flow::ui
