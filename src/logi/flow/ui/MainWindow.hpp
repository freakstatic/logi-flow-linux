#pragma once

#include "logi/flow/ui/ClipboardStartupPolicy.hpp"
#include "logi/flow/ui/DaemonManager.hpp"
#include "logi/flow/ui/DaemonStatusModel.hpp"
#include "logi/flow/ui/EdgeAutomationState.hpp"
#include "logi/flow/ui/PeerPlacement.hpp"

#include <QBoxLayout>
#include <QByteArray>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QFrame>
#include <QGridLayout>
#include <QLabel>
#include <QMainWindow>
#include <QPushButton>
#include <QSet>
#include <QTextEdit>
#include <QTimer>

#include <optional>
#include <vector>

namespace logi::flow::ui {

class TrayIcon;
class EdgeDetector;
class DaemonControlClient;
class ClipboardController;
class PortalEdgeDetector;
class PortalClipboard;
class SettingsDialog;
class TopologyCanvas;

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(QWidget* parent = nullptr, bool edgeTestOnly = false);
    ~MainWindow() override;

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
    void openSettings();
    void openActivityLog();
    void retryAutomaticEdges();

    [[nodiscard]] bool canRetryAutomaticEdges() const;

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

protected:
    void changeEvent(QEvent* event) override;

private:
    void setupUi();
    QFrame* buildWindowBar();
    QHBoxLayout* buildTopBar();
    QFrame* buildSummaryBand();
    void setupSettingsDialog();
    void setupTopologyCanvas();
    void bindPeerCardInteractions(QFrame* frame, QPushButton* menuButton);
    void showPeerCardMenu(QFrame* frame, const QPoint& globalPos);
    void setupActivityDialog();
    void updatePermissionSummary();
    void updateStatusDisplay();
    void renderEmptyStatus();
    void renderStatusSummary(const DaemonStatus& status);
    void renderSinglePeerCards(const DaemonStatus& status, const PeerTopology& topology);
    void handleControlResponse(const QString& command, const QString& response);
    void handleStatusPollUpdate(DaemonStatus parsedStatus);
    void processMultiPeerStatusEvents(const DaemonStatus& status, const StatusEvents& events, bool wasMultiPeer,
                                      const QString& oldDaemon);
    void syncClipboardTargetFromStatus(const DaemonStatus& status, bool legacySingleton);
    void handleControlCommandReply(const QString& command, const QString& response);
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
    void updateAutomaticEdges();
    void updateClipboardStartup();
    void suspendAutomaticEdgesForFlowOff();
    void pauseAutomaticEdges(const QString& reason);
    void recoverMultiPeerHandoff(const QString& reason);

    QLabel* _status_label{nullptr};
    QLabel* _connected_label{nullptr};
    QLabel* _flow_channel_label{nullptr};
    QLabel* _session_frames_label{nullptr};
    QLabel* _advertising_label{nullptr};
    QLabel* _enabled_label{nullptr};
    QLabel* _edge_label{nullptr};
    QLabel* _placement_label{nullptr};
    QLabel* _clipboard_label{nullptr};
    QPushButton* _clipboard_portal_button{nullptr};
    QCheckBox* _clipboard_startup_check{nullptr};
    ClipboardStartupPolicy _clipboard_startup;
    PortalClipboard* _portal_clipboard{nullptr};
    bool _use_clipboard_portal{false};
    QLabel* _peer_card_title_label{nullptr};
    QLabel* _peer_card_detail_label{nullptr};
    QLabel* _peer_card_state_label{nullptr};
    QFrame* _peer_card_frame{nullptr};
    QLabel* _secondary_peer_card_title_label{nullptr};
    QLabel* _secondary_peer_card_detail_label{nullptr};
    QLabel* _secondary_peer_card_state_label{nullptr};
    QFrame* _secondary_peer_card_frame{nullptr};
    TopologyCanvas* _topology_canvas{nullptr};
    QFrame* _peer_cards_container{nullptr};
    QBoxLayout* _peer_cards_layout{nullptr};
    QLabel* _local_card_title_label{nullptr};
    QLabel* _local_card_detail_label{nullptr};
    QLabel* _local_card_state_label{nullptr};
    QFrame* _local_card_frame{nullptr};
    QFrame* _connection_widget{nullptr};
    QBoxLayout* _topology_cluster_layout{nullptr};
    QGridLayout* _multi_peer_layout{nullptr};
    QBoxLayout* _connection_bridge_layout{nullptr};
    QFrame* _connection_line_left{nullptr};
    QFrame* _connection_line_right{nullptr};
    QLabel* _drag_ghost_label{nullptr};
    QDialog* _activity_window{nullptr};
    QTextEdit* _log_view{nullptr};
    QPushButton* _activity_button{nullptr};
    QPushButton* _clear_log_btn{nullptr};
    int _unread_log_events{0};
    QCheckBox* _flow_toggle_btn{nullptr};
    QPushButton* _advertise_btn{nullptr};
    QPushButton* _settings_button{nullptr};
    QPushButton* _maximize_btn{nullptr};
    SettingsDialog* _settings_dialog{nullptr};
    QDialog* _settings_window{nullptr};
    QPushButton* _unpair_btn{nullptr};
    QComboBox* _input_device_combo{nullptr};
    QComboBox* _edge_backend_combo{nullptr};
    QPushButton* _portal_arm_button{nullptr};
    QCheckBox* _continuous_edge_test{nullptr};
    QTimer _test_resume_timer;
    unsigned _test_edges{0};
    bool _test_return_guard{false};
    bool _test_guard_seen{false};
    QTimer _auto_resume_timer;
    EdgeAutomationState _edge_auto;
    bool _use_portal{false};
    bool _edge_test_only{false};

    QComboBox* _flow_keyboard_combo{nullptr};
    QPushButton* _refresh_devices_btn{nullptr};
    QLabel* _daemon_status_label{nullptr};
    QPushButton* _daemon_toggle_btn{nullptr};

    DaemonManager* _daemon_manager{nullptr};
    DaemonControlClient* _control_client{nullptr};
    ClipboardController* _clipboard_controller{nullptr};
    bool _restart_managed_daemon_after_mouse_change{false};
    QVector<DaemonManager::HidDevice> _hid_devices;
    bool _flow_keyboard_combo_ready{false};
    QString _configured_flow_device_path;
    QString _configured_keyboard_device_path;
    QString _selected_input_device_path;

    QTimer* _poll_timer{nullptr};
    bool _status_poll_in_flight{false};
    bool _daemon_connected{false};
    DaemonStatusModel _status_model;
    std::optional<bool> _pending_enabled_state;
    QPushButton* _retry_edges_button{nullptr};
    std::optional<int> _applied_peer_placement_side;
    QPoint _drag_grab_offset;
    std::optional<int> _user_peer_placement_side;
    std::optional<int> _peer_placement_direction;
    PeerPlacements _peer_placements;
    QSet<QString> _loaded_peer_placements;
    QMap<QString, int> _peer_card_slots;
    QString _drag_peer_id;
    QString _peer_placement_notice;
    struct Handoff {
        QString peerId, connection, daemonInstance;
        quint64 request{0}, layout{0};
        bool switchSent{false};
    };
    std::optional<Handoff> _handoff;
    quint64 _next_handoff_request{0};
    QTimer _handoff_limit;
    QString _clipboard_peer_id, _clipboard_connection, _clipboard_daemon;

    EdgeDetector* _edge_detector{nullptr};
    PortalEdgeDetector* _portal_detector{nullptr};

    friend struct MainWindowEdgeTestAccess;
};

}
