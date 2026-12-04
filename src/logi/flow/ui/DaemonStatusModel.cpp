#include "logi/flow/ui/DaemonStatusModel.hpp"

#include "logi/flow/ui/StatusLine.hpp"

#include <QRegularExpression>

#include <algorithm>
#include <set>
#include <utility>

namespace logi::flow::ui {
namespace {

StatusChannel channel(const QString& value) {
    bool ok = false;
    const auto parsed = value.toUInt(&ok);
    return ok && parsed <= 255 ? StatusChannel(parsed) : std::nullopt;
}

PeerStatus parsePeer(const QMap<QString, QString>& fields, const QString& prefix) {
    PeerStatus peer;
    peer.id = fields.value(prefix + "id");
    peer.hostName = fields.value(prefix + "host");
    peer.address = fields.value(prefix + "address");
    peer.channel = channel(fields.value(prefix + "channel"));
    peer.enabled = fields.value(prefix + "enabled", "true") == "true";
    peer.connected = fields.value(prefix + "connected", "0") == "1";
    peer.paired = fields.value(prefix + "paired") == "1";
    peer.ready = fields.value(prefix + "ready") == "1";
    const auto side = fields.value(prefix + "horizontalSide");
    if (side == "left" || side == "right")
        peer.horizontalSide = side == "left" ? 0 : 1;
    peer.connection = fields.value(prefix + "connection");
    peer.sessionKeyId = fields.value(prefix + "sessionKeyId");
    peer.sessionFrames = fields.value(prefix + "sessionFrames").toULongLong();
    peer.clipboard = {fields.value(prefix + "clipboardPending") == "1", fields.value(prefix + "clipboardId"),
                      fields.value(prefix + "clipboardFormat")};
    QMap<QString, QString> flowFields;
    for (auto it = fields.cbegin(); it != fields.cend(); ++it)
        if (it.key().startsWith(prefix + "peerFlow."))
            flowFields.insert(it.key().mid(prefix.size()), it.value());
    peer.flow = parseFlowStatus(flowFields);
    peer.ackRequestId =
        fields.value(prefix + "ackRequestId", fields.value(prefix + "peerFlow.ackRequestId")).toULongLong();
    if (fields.contains(prefix + "hostHex")) {
        const auto hex = fields.value(prefix + "hostHex");
        static const QRegularExpression validHex("^(?:[0-9a-fA-F]{2}){0,256}$");
        if (validHex.match(hex).hasMatch())
            peer.hostName = QString::fromUtf8(QByteArray::fromHex(hex.toLatin1()));
    }
    // These opaque tokens are copied into TCP commands. Never permit syntax.
    static const QRegularExpression token("^[A-Za-z0-9_.:-]{1,256}$");
    if (!peer.id.isEmpty() && !token.match(peer.id).hasMatch())
        peer.id.clear();
    if (!peer.connection.isEmpty() && !token.match(peer.connection).hasMatch())
        peer.connection.clear();
    return peer;
}

std::vector<PeerStatus> parsePeers(const QMap<QString, QString>& fields) {
    bool ok = false;
    const int count = fields.value("peerCount").toInt(&ok);
    if (!ok || count <= 0)
        return {};
    // Iterate only indexes actually present, not an untrusted peerCount. Sparse
    // tables retain their index order without an arbitrarily large empty loop.
    std::set<int> indexes;
    for (auto it = fields.cbegin(); it != fields.cend(); ++it) {
        const auto& name = it.key();
        if (!name.startsWith("peer"))
            continue;
        const int dot = name.indexOf('.', 4);
        if (dot < 0 || (name.mid(dot + 1) != "host" && name.mid(dot + 1) != "address" && name.mid(dot + 1) != "id" &&
                        name.mid(dot + 1) != "hostHex"))
            continue;
        const int index = name.mid(4, dot - 4).toInt(&ok);
        if (ok && index >= 0 && index < count)
            indexes.insert(index);
    }
    std::vector<PeerStatus> peers;
    for (int index : indexes) {
        auto peer = parsePeer(fields, QString("peer%1.").arg(index));
        if (peer.hasIdentity())
            peers.push_back(std::move(peer));
    }
    return peers;
}

}  // namespace

bool PeerStatus::hasIdentity() const {
    return !id.isEmpty() || !address.isEmpty() || (!hostName.isEmpty() && hostName != QStringLiteral("—"));
}

bool PeerStatus::sameIdentity(const PeerStatus& other) const {
    if (!id.isEmpty() || !other.id.isEmpty())
        return !id.isEmpty() && id == other.id;
    return hostName == other.hostName && address == other.address && channel == other.channel;
}

std::optional<DaemonStatus> parseDaemonStatus(const QString& response) {
    const auto cleaned = response.trimmed();
    if (cleaned != "ok" && !cleaned.startsWith("ok "))
        return std::nullopt;
    const auto fields = parseStatusLine(cleaned);
    DaemonStatus status;
    bool versionValid = false;
    status.protocolVersion = fields.value("protocolVersion", "1").toInt(&versionValid);
    if (!versionValid || status.protocolVersion < 1)
        return std::nullopt;
    status.capabilities = fields.value("capabilities").split(',', Qt::SkipEmptyParts);
    status.daemonInstance = fields.value("daemonInstance");
    status.selectedPeerId = fields.value("selectedPeerId");
    status.handoffPeerId = fields.value("handoffPeerId");
    status.handoffConnection = fields.value("handoffConnection");
    status.handoffRequestId = fields.value("handoffRequestId").toULongLong();
    status.handoffPending = fields.value("handoffPending") == "1";
    status.removalPending = fields.value("removalPending") == "1";
    if (fields.value("flowMouseLocal") == "1")
        status.localMouse = true;
    else if (fields.value("flowMouseLocal") == "0")
        status.localMouse = false;
    status.connected = fields.value("connected", "0") == "1";
    status.ready = fields.value("ready", "0") == "1";
    status.paired = fields.value("paired", "0") == "1";
    status.advertising = fields.value("advertising", "0") == "1";
    status.pairing = fields.value("pairing", "0") == "1";
    bool ok = false;
    const auto remaining = fields.value("advertiseRemainingMs").toLongLong(&ok);
    if (ok && remaining >= 0)
        status.advertiseRemaining = std::chrono::milliseconds(remaining);
    status.flowEnabled = fields.value("flowEnabled", "1") == "1";
    status.peerEnabled = fields.value("peerEnabled", fields.value("enabled", "true")) == "true";
    status.localChannel = channel(fields.value("flowChannel"));
    const auto frames = fields.value("sessionFrames").toULongLong(&ok);
    if (ok)
        status.sessionFrames = frames;
    status.sessionKeyId = fields.value("sessionKeyId");
    status.peer = {};
    status.peer.hostName = fields.value("peer");
    status.peer.address = fields.value("peerAddress");
    status.peer.channel = channel(fields.value("peerChannel"));
    status.peer.enabled = fields.value("enabled", "true") == "true";
    status.peer.connected = status.connected;
    status.peers = parsePeers(fields);
    if (status.multiPeer()) {
        std::set<QString> ids;
        // Ambiguous/identity-less indexed tables fail closed, never fall back
        // to the selected top-level view for commands.
        for (const auto& peer : status.peers)
            if (peer.id.isEmpty() || !ids.insert(peer.id).second)
                return std::nullopt;
        bool countValid = false;
        const auto count = fields.value("peerCount").toInt(&countValid);
        if (!countValid || count < 0 || count > 2 || size_t(count) != status.peers.size() ||
            status.daemonInstance.isEmpty())
            return std::nullopt;
        static const QRegularExpression indexedField("^peer([0-9]+)\\.");
        for (auto it = fields.cbegin(); it != fields.cend(); ++it) {
            const auto match = indexedField.match(it.key());
            if (match.hasMatch()) {
                const auto index = match.captured(1).toInt(&countValid);
                if (!countValid || index >= count || match.captured(1) != QString::number(index))
                    return std::nullopt;
            }
        }
        std::ranges::sort(status.peers, {}, &PeerStatus::id);
    }
    status.clipboard = {
        .pending = fields.value("clipboardPending", "0") == "1",
        .id = fields.value("clipboardId"),
        .format = fields.value("clipboardFormat"),
    };
    status.flow = parseFlowStatus(fields);
    return status;
}

PeerTopology peerTopology(const DaemonStatus& status) {
    PeerTopology topology;
    if (!status.peers.empty()) {
        auto primary = status.multiPeer()
                           ? status.peers.begin()
                           : std::ranges::find_if(status.peers, [](const PeerStatus& peer) { return peer.connected; });
        if (primary == status.peers.end())
            primary = status.peers.begin();
        topology.primary = *primary;
        for (const auto& peer : status.peers) {
            if (!peer.sameIdentity(*primary)) {
                topology.secondary = peer;
                break;
            }
        }
    } else if (!status.multiPeer() && status.peer.hasIdentity()) {
        topology.primary = status.peer;
    }
    const auto& primary = topology.primary ? *topology.primary : status.peer;
    topology.showBridge =
        status.daemonAvailable &&
        (status.multiPeer() ? std::ranges::any_of(status.peers, [](const auto& peer) { return peer.connected; })
                            : primary.connected);
    return topology;
}

std::optional<QString> targetedPeerCommand(const DaemonStatus& status, const QString& action, const QString& peerId) {
    if (!status.multiPeer() || !status.daemonAvailable ||
        (action != "unpair" && action != "peer-enable" && action != "peer-disable"))
        return std::nullopt;
    const auto* peer = status.findPeer(peerId);
    static const QRegularExpression token("^[A-Za-z0-9_.:-]{1,256}$");
    if (!peer || !token.match(peerId).hasMatch())
        return std::nullopt;
    auto command = action + " peer-id=" + peerId;
    if (action == "unpair") {
        if (!peer->paired || status.removalPending)
            return std::nullopt;
        if (peer->connected) {
            if (!token.match(peer->connection).hasMatch())
                return std::nullopt;
            command += " connection=" + peer->connection;
        }
    }
    return command + '\n';
}

QString channelText(StatusChannel value, const QString& unknown) {
    return value ? QString::number(*value) : unknown;
}

QString easySwitchChannelText(StatusChannel value, const QString& unknown) {
    return value ? QString::number(*value + 1) : unknown;
}

StatusEvents DaemonStatusModel::accept(DaemonStatus status) {
    StatusEvents events;
    if (status.multiPeer()) {
        QMap<QString, EventCursor> next;
        for (const auto& peer : status.peers) {
            if (!peer.connected || peer.connection.isEmpty())
                continue;
            const auto key = status.daemonInstance + '\n' + peer.id + '\n' + peer.connection;
            const bool known = _peer_cursors.contains(key);
            auto cursor = _peer_cursors.value(key);
            StatusEvents::PeerEvent event{peer.id, peer.connection, {}, {}, peer.ackRequestId};
            if (peer.flow.move) {
                if (known && !_suppress_next_events && peer.flow.move->sequence > cursor.move)
                    event.move = peer.flow.move;
                cursor.move = std::max(cursor.move, quint64(peer.flow.move->sequence));
            }
            if (peer.flow.acknowledgement) {
                if (known && !_suppress_next_events && peer.flow.acknowledgement->sequence > cursor.ack)
                    event.acknowledgement = peer.flow.acknowledgement;
                cursor.ack = std::max(cursor.ack, quint64(peer.flow.acknowledgement->sequence));
            }
            if (event.move || event.acknowledgement)
                events.peers.push_back(std::move(event));
            next.insert(key, cursor);
        }
        _peer_cursors = std::move(next);
    } else
        _peer_cursors.clear();
    if (!status.multiPeer() && status.flow.move) {
        const auto& move = *status.flow.move;
        if (_has_status && !_suppress_next_events && move.sequence != _last_move_sequence)
            events.move = move;
        _last_move_sequence = move.sequence;
    }
    if (!status.multiPeer() && status.flow.acknowledgement) {
        if (!_suppress_next_events && status.flow.acknowledgement->sequence != _last_ack_sequence)
            events.acknowledgement = status.flow.acknowledgement;
        _last_ack_sequence = status.flow.acknowledgement->sequence;
    }
    _status = std::move(status);
    _topology = peerTopology(_status);
    _has_status = true;
    _suppress_next_events = false;
    return events;
}

void DaemonStatusModel::connectionLost() {
    auto resetPeerLiveState = [](PeerStatus& peer) {
        peer.connected = peer.ready = false;
        peer.connection.clear();
        peer.sessionKeyId.clear();
        peer.sessionFrames = 0;
        peer.ackRequestId = 0;
        peer.clipboard = {};
        peer.flow = {};
    };
    _status.daemonAvailable = false;
    _status.connected = _status.ready = false;
    _status.advertising = _status.pairing = false;
    _status.advertiseRemaining = std::chrono::milliseconds(0);
    _status.sessionFrames = 0;
    _status.sessionKeyId.clear();
    _status.clipboard = {};
    _status.flow = {};
    _status.localMouse.reset();
    resetPeerLiveState(_status.peer);
    for (auto& peer : _status.peers)
        resetPeerLiveState(peer);
    _status.handoffPeerId.clear();
    _status.handoffConnection.clear();
    _status.handoffRequestId = 0;
    _status.handoffPending = _status.removalPending = false;
    _peer_cursors.clear();
    // Keep the displayed primary stable, even when it wasn't the first indexed
    // peer. Loss of the daemon must not silently swap the computer cards.
    for (auto* peer : {&_topology.primary, &_topology.secondary})
        if (*peer)
            resetPeerLiveState(**peer);
    _topology.showBridge = false;
    // The first recovered snapshot is a baseline, not a new cursor/ACK event.
    _suppress_next_events = true;
}

const PeerStatus& DaemonStatusModel::primaryPeer() const {
    return _topology.primary ? *_topology.primary : _status.peer;
}

QString DaemonStatusModel::peerSessionIdentity() const {
    const auto& peer = primaryPeer();
    if (_status.multiPeer())
        return _status.daemonInstance + '\n' + peer.id + '\n' + peer.connection;
    return peer.hostName + '\n' + peer.address + '\n' + _status.sessionKeyId;
}

const PeerStatus* DaemonStatus::findPeer(const QString& id) const {
    const auto it = std::ranges::find(peers, id, &PeerStatus::id);
    return it == peers.end() ? nullptr : &*it;
}

std::optional<HorizontalPeerSide> DaemonStatusModel::inferredPeerSide() const {
    const auto local = _status.localChannel;
    const auto remote = primaryPeer().channel;
    if (!local || !remote || local == remote)
        return _status.paired ? std::optional(HorizontalPeerSide::Right) : std::nullopt;
    return *remote < *local ? HorizontalPeerSide::Left : HorizontalPeerSide::Right;
}

}  // namespace logi::flow::ui
