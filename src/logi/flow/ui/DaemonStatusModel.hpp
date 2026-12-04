#pragma once

#include "logi/flow/control/FlowStatus.hpp"

#include <QMap>
#include <QMetaType>
#include <QString>
#include <QStringList>

#include <chrono>
#include <optional>
#include <vector>

namespace logi::flow::ui {

// Channels are zero-based control metadata. Only presentation adds one for
// Easy-Switch labels; no wire/channel conversion takes place in this model.
using StatusChannel = std::optional<quint32>;

struct ClipboardStatus {
    bool pending = false;
    QString id;
    QString format;
};

struct PeerStatus {
    QString hostName;
    QString address;
    StatusChannel channel;
    bool enabled = true;
    bool connected = false;
    QString id;
    bool paired = false;
    bool ready = false;
    QString connection;
    QString sessionKeyId;
    quint64 sessionFrames = 0;
    ClipboardStatus clipboard;
    control::FlowStatus flow;
    quint64 ackRequestId = 0;
    std::optional<int> horizontalSide;

    [[nodiscard]] bool hasIdentity() const;
    [[nodiscard]] bool sameIdentity(const PeerStatus& other) const;
    [[nodiscard]] bool switchable() const {
        return !id.isEmpty() && !connection.isEmpty() && enabled && connected && paired && ready;
    }
};

struct DaemonStatus {
    // UI snapshot validity, not a wire field or remote discovery/power status.
    bool daemonAvailable = true;
    bool connected = false;
    bool ready = false;
    bool paired = false;
    bool advertising = false;
    bool pairing = false;
    std::chrono::milliseconds advertiseRemaining{0};
    bool flowEnabled = true;
    bool peerEnabled = true;
    StatusChannel localChannel;
    quint64 sessionFrames = 0;
    QString sessionKeyId;
    PeerStatus peer;  // Legacy top-level fields remain the fallback for old daemons.
    std::vector<PeerStatus> peers;
    ClipboardStatus clipboard;
    control::FlowStatus flow;
    std::optional<bool> localMouse;
    int protocolVersion = 1;
    QStringList capabilities;
    QString daemonInstance;
    QString selectedPeerId;
    QString handoffPeerId;
    QString handoffConnection;
    quint64 handoffRequestId = 0;
    bool handoffPending = false;
    bool removalPending = false;
    [[nodiscard]] bool multiPeer() const { return protocolVersion >= 2 && capabilities.contains("multi-peer"); }
    [[nodiscard]] const PeerStatus* findPeer(const QString& id) const;
};

struct PeerTopology {
    std::optional<PeerStatus> primary;
    std::optional<PeerStatus> secondary;
    bool showBridge = false;
};

enum class HorizontalPeerSide {
    Left,
    Right
};

[[nodiscard]] std::optional<DaemonStatus> parseDaemonStatus(const QString& response);
[[nodiscard]] PeerTopology peerTopology(const DaemonStatus& status);
// Pure targeted command policy; never falls back to selected/first peer.
[[nodiscard]] std::optional<QString> targetedPeerCommand(const DaemonStatus& status, const QString& action,
                                                         const QString& peerId);
[[nodiscard]] QString channelText(StatusChannel channel, const QString& unknown = QStringLiteral("unknown"));
[[nodiscard]] QString easySwitchChannelText(StatusChannel channel, const QString& unknown = QStringLiteral("unknown"));

struct StatusEvents {
    std::optional<control::FlowMove> move;
    std::optional<control::SwitchAcknowledgement> acknowledgement;
    struct PeerEvent {
        QString peerId;
        QString connection;
        std::optional<control::FlowMove> move;
        std::optional<control::SwitchAcknowledgement> acknowledgement;
        quint64 ackRequestId = 0;
    };
    std::vector<PeerEvent> peers;
};

// Own the accepted snapshot and notification cursors. Widget re-rendering must
// not re-parse text, replay a cursor movement, or consume an acknowledgement.
class DaemonStatusModel {
public:
    DaemonStatusModel() { _status.daemonAvailable = false; }
    StatusEvents accept(DaemonStatus status);
    // Retain saved identity/settings, but discard all live session facts.
    void connectionLost();
    [[nodiscard]] bool hasStatus() const { return _has_status; }
    [[nodiscard]] const DaemonStatus& status() const { return _status; }
    [[nodiscard]] const PeerTopology& topology() const { return _topology; }
    [[nodiscard]] const PeerStatus& primaryPeer() const;
    [[nodiscard]] QString peerSessionIdentity() const;
    [[nodiscard]] std::optional<HorizontalPeerSide> inferredPeerSide() const;

private:
    DaemonStatus _status;
    PeerTopology _topology;
    bool _has_status = false;
    bool _suppress_next_events = false;
    quint64 _last_move_sequence = 0;
    quint64 _last_ack_sequence = 0;
    struct EventCursor {
        quint64 move = 0, ack = 0;
    };
    QMap<QString, EventCursor> _peer_cursors;
};

}  // namespace logi::flow::ui

Q_DECLARE_METATYPE(logi::flow::ui::DaemonStatus)
Q_DECLARE_METATYPE(logi::flow::ui::PeerTopology)
