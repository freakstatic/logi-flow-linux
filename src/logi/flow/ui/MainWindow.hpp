#pragma once

#include <QLabel>
#include <QMainWindow>
#include <QPushButton>
#include <QTextEdit>
#include <QTimer>

#include <optional>

namespace logi::flow::ui {

class TrayIcon;
class EdgeDetector;

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;

    // Public for TrayIcon — one-shot command to daemon
    void sendControlCommand(const QString& command);

signals:
    void statusUpdated(bool connected, const QString& peer, const QString& statusLine);

public slots:
    void onAdvertise();
    void onScan();
    void onUnpair();
    void onEnable();
    void onDisable();

private slots:
    void onPollStatus();
    void onEdgeTriggered(int direction, double pos);
    void onEdgeDetectorError(const QString& message);
    void onClipboardChanged();

private:
    void setupUi();
    void updateStatusDisplay();
    void handleControlResponse(const QString& command, const QString& response);
    std::optional<int> expectedEdgeDirection() const;
    void positionCursorFromPeerFlow(int direction, double pos);

    // UI elements
    QLabel* m_statusLabel = nullptr;
    QLabel* m_connectedLabel = nullptr;
    QLabel* m_peerLabel = nullptr;
    QLabel* m_flowChannelLabel = nullptr;
    QLabel* m_sessionFramesLabel = nullptr;
    QLabel* m_advertisingLabel = nullptr;
    QLabel* m_enabledLabel = nullptr;
    QLabel* m_edgeLabel = nullptr;
    QTextEdit* m_logView = nullptr;
    QPushButton* m_advertiseBtn = nullptr;
    QPushButton* m_scanBtn = nullptr;
    QPushButton* m_unpairBtn = nullptr;
    QPushButton* m_enableBtn = nullptr;
    QPushButton* m_disableBtn = nullptr;

    // Polling timer (no persistent socket — one-shot TCP per command)
    QTimer* m_pollTimer = nullptr;
    bool m_statusPollInFlight = false;
    bool m_daemonConnected = false;
    QString m_statusResponse;

    // Parsed status fields
    bool m_flowConnected = false;
    bool m_flowPaired = false;
    bool m_advertising = false;
    bool m_clipboardPending = false;
    int m_advertiseRemainingMs = 0;
    QString m_peerHostName;
    QString m_peerAddress;
    QString m_peerChannel;
    bool m_enabled = true;
    QString m_flowChannel;
    int m_sessionFrames = 0;
    QString m_sessionKeyId;
    quint64 m_lastPeerFlowSeq = 0;
    quint64 m_lastLocalFlowAckSeq = 0;
    quint64 m_lastRemoteClipboardSeq = 0;
    bool m_seenStatus = false;
    bool m_waitingForSwitchAck = false;
    bool m_applyingRemoteClipboard = false;
    bool m_clipboardPullInFlight = false;
    std::optional<int> m_peerPlacementDirection;
    QString m_lastSentClipboardHex;

    // Edge detection
    EdgeDetector* m_edgeDetector = nullptr;

    friend class TrayIcon;
};

}  // namespace logi::flow::ui
