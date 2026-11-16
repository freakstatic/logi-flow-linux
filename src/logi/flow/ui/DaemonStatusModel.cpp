#include "logi/flow/ui/DaemonStatusModel.hpp"

#include "logi/flow/ui/StatusLine.hpp"

#include <algorithm>
#include <set>
#include <utility>
#include <QRegularExpression>

namespace logi::flow::ui {
namespace {

StatusChannel channel(const QString& value) {
    bool ok = false;
    const auto parsed = value.toUInt(&ok);
    return ok && parsed <= 255 ? StatusChannel(parsed) : std::nullopt;
}

PeerStatus parsePeer(const QMap<QString, QString>& fields, const QString& prefix) {
    auto peer = PeerStatus{
        .hostName = fields.value(prefix + "host"),
        .address = fields.value(prefix + "address"),
        .channel = channel(fields.value(prefix + "channel")),
        .enabled = fields.value(prefix + "enabled", "true") == "true",
        .connected = fields.value(prefix + "connected", "0") == "1",
    };
    peer.id = fields.value(prefix + "id");
    peer.paired = fields.value(prefix + "paired") == "1";
    peer.ready = fields.value(prefix + "ready") == "1";
    peer.connection = fields.value(prefix + "connection");
    peer.sessionKeyId = fields.value(prefix + "sessionKeyId");
    peer.sessionFrames = fields.value(prefix + "sessionFrames").toULongLong();
    peer.clipboard = {fields.value(prefix + "clipboardPending") == "1",
                      fields.value(prefix + "clipboardId"), fields.value(prefix + "clipboardFormat")};
    QMap<QString, QString> flowFields;
    for (auto it = fields.cbegin(); it != fields.cend(); ++it)
        if (it.key().startsWith(prefix + "peerFlow."))
            flowFields.insert(it.key().mid(prefix.size()), it.value());
    peer.flow = parseFlowStatus(flowFields);
    peer.ackRequestId = fields.value(prefix + "ackRequestId",
                                    fields.value(prefix + "peerFlow.ackRequestId")).toULongLong();
    if (fields.contains(prefix + "hostHex")) {
        const auto hex = fields.value(prefix + "hostHex");
        static const QRegularExpression validHex("^(?:[0-9a-fA-F]{2}){0,256}$");
        if (validHex.match(hex).hasMatch())
            peer.hostName = QString::fromUtf8(QByteArray::fromHex(hex.toLatin1()));
    }
    // These opaque tokens are copied into TCP commands. Never permit syntax.
    static const QRegularExpression token("^[A-Za-z0-9_.:-]{1,256}$");
    if (!peer.id.isEmpty() && !token.match(peer.id).hasMatch()) peer.id.clear();
    if (!peer.connection.isEmpty() && !token.match(peer.connection).hasMatch()) peer.connection.clear();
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
        if (dot < 0 || (name.mid(dot + 1) != "host" && name.mid(dot + 1) != "address" &&
                       name.mid(dot + 1) != "id" && name.mid(dot + 1) != "hostHex"))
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
    if (!id.isEmpty() || !other.id.isEmpty()) return !id.isEmpty() && id == other.id;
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
    if (!versionValid || status.protocolVersion < 1) return std::nullopt;
    status.capabilities = fields.value("capabilities").split(',', Qt::SkipEmptyParts);
    status.daemonInstance = fields.value("daemonInstance");
    status.selectedPeerId = fields.value("selectedPeerId");
    status.handoffPeerId = fields.value("handoffPeerId");
    status.handoffConnection = fields.value("handoffConnection");
    status.handoffRequestId = fields.value("handoffRequestId").toULongLong();
    status.handoffPending = fields.value("handoffPending") == "1";
    status.removalPending = fields.value("removalPending") == "1";
    if (fields.value("flowMouseLocal") == "1") status.localMouse = true;
    else if (fields.value("flowMouseLocal") == "0") status.localMouse = false;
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
    status.peer = {
        .hostName = fields.value("peer"),
        .address = fields.value("peerAddress"),
        .channel = channel(fields.value("peerChannel")),
        .enabled = fields.value("enabled", "true") == "true",
        .connected = status.connected,
    };
    status.peers = parsePeers(fields);
    if (status.multiPeer()) {
        std::set<QString> ids;
        // Ambiguous/identity-less indexed tables fail closed, never fall back
        // to the selected top-level view for commands.
        for (const auto& peer : status.peers)
            if (peer.id.isEmpty() || !ids.insert(peer.id).second) return std::nullopt;
        bool countValid = false;
        const auto count = fields.value("peerCount").toInt(&countValid);
        if (!countValid || count < 0 || count > 2 || size_t(count) != status.peers.size() ||
            status.daemonInstance.isEmpty()) return std::nullopt;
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
        auto primary = status.multiPeer() ? status.peers.begin()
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
    topology.showBridge = status.daemonAvailable && (status.multiPeer()
        ? std::ranges::any_of(status.peers, [](const auto& peer) { return peer.connected; }) : primary.connected);
    return topology;
}

std::optional<QString> targetedPeerCommand(const DaemonStatus& status, const QString& action, const QString& peerId) {
    if (!status.multiPeer() || !status.daemonAvailable ||
        (action != "unpair" && action != "peer-enable" && action != "peer-disable")) return std::nullopt;
    const auto* peer = status.findPeer(peerId);
    static const QRegularExpression token("^[A-Za-z0-9_.:-]{1,256}$");
    if (!peer || !token.match(peerId).hasMatch()) return std::nullopt;
    auto command = action + " peer-id=" + peerId;
    if (action == "unpair") {
        if (!peer->paired || status.removalPending) return std::nullopt;
        if (peer->connected) {
            if (!token.match(peer->connection).hasMatch()) return std::nullopt;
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
            if (!peer.connected || peer.connection.isEmpty()) continue;
            const auto key = status.daemonInstance + '\n' + peer.id + '\n' + peer.connection;
            const bool known = m_peerCursors.contains(key);
            auto cursor = m_peerCursors.value(key);
            StatusEvents::PeerEvent event{peer.id, peer.connection, {}, {}, peer.ackRequestId};
            if (peer.flow.move) {
                if (known && !m_suppressNextEvents && peer.flow.move->sequence > cursor.move)
                    event.move = peer.flow.move;
                cursor.move = std::max(cursor.move, quint64(peer.flow.move->sequence));
            }
            if (peer.flow.acknowledgement) {
                if (known && !m_suppressNextEvents && peer.flow.acknowledgement->sequence > cursor.ack)
                    event.acknowledgement = peer.flow.acknowledgement;
                cursor.ack = std::max(cursor.ack, quint64(peer.flow.acknowledgement->sequence));
            }
            if (event.move || event.acknowledgement) events.peers.push_back(std::move(event));
            next.insert(key, cursor);
        }
        m_peerCursors = std::move(next);
    } else m_peerCursors.clear();
    if (!status.multiPeer() && status.flow.move) {
        const auto& move = *status.flow.move;
        if (m_hasStatus && !m_suppressNextEvents && move.sequence != m_lastMoveSequence)
            events.move = move;
        m_lastMoveSequence = move.sequence;
    }
    if (!status.multiPeer() && status.flow.acknowledgement) {
        if (!m_suppressNextEvents && status.flow.acknowledgement->sequence != m_lastAckSequence)
            events.acknowledgement = status.flow.acknowledgement;
        m_lastAckSequence = status.flow.acknowledgement->sequence;
    }
    m_status = std::move(status);
    m_topology = peerTopology(m_status);
    m_hasStatus = true;
    m_suppressNextEvents = false;
    return events;
}

void DaemonStatusModel::connectionLost() {
    m_status.daemonAvailable = false;
    m_status.connected = m_status.ready = false;
    m_status.advertising = m_status.pairing = false;
    m_status.advertiseRemaining = std::chrono::milliseconds(0);
    m_status.sessionFrames = 0;
    m_status.sessionKeyId.clear();
    m_status.clipboard = {};
    m_status.flow = {};
    m_status.localMouse.reset();
    m_status.peer.connected = false;
    for (auto& peer : m_status.peers) {
        peer.connected = peer.ready = false;
        peer.connection.clear();
        peer.sessionKeyId.clear();
        peer.sessionFrames = 0;
        peer.clipboard = {};
        peer.flow = {};
    }
    m_status.handoffPeerId.clear();
    m_status.handoffConnection.clear();
    m_status.handoffRequestId = 0;
    m_status.handoffPending = m_status.removalPending = false;
    m_peerCursors.clear();
    // Keep the displayed primary stable, even when it wasn't the first indexed
    // peer. Loss of the daemon must not silently swap the computer cards.
    for (auto* peer : {&m_topology.primary, &m_topology.secondary})
        if (*peer) {
            (*peer)->connected = (*peer)->ready = false;
            (*peer)->connection.clear();
            (*peer)->sessionKeyId.clear();
            (*peer)->sessionFrames = 0;
            (*peer)->clipboard = {};
            (*peer)->flow = {};
        }
    m_topology.showBridge = false;
    // The first recovered snapshot is a baseline, not a new cursor/ACK event.
    m_suppressNextEvents = true;
}

const PeerStatus& DaemonStatusModel::primaryPeer() const {
    return m_topology.primary ? *m_topology.primary : m_status.peer;
}

QString DaemonStatusModel::peerSessionIdentity() const {
    const auto& peer = primaryPeer();
    if (m_status.multiPeer())
        return m_status.daemonInstance + '\n' + peer.id + '\n' + peer.connection;
    return peer.hostName + '\n' + peer.address + '\n' + m_status.sessionKeyId;
}

const PeerStatus* DaemonStatus::findPeer(const QString& id) const {
    const auto it = std::ranges::find(peers, id, &PeerStatus::id);
    return it == peers.end() ? nullptr : &*it;
}

std::optional<HorizontalPeerSide> DaemonStatusModel::inferredPeerSide() const {
    const auto local = m_status.localChannel;
    const auto remote = primaryPeer().channel;
    if (!local || !remote || local == remote)
        return m_status.paired ? std::optional(HorizontalPeerSide::Right) : std::nullopt;
    return *remote < *local ? HorizontalPeerSide::Left : HorizontalPeerSide::Right;
}

}  // namespace logi::flow::ui
