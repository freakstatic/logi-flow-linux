#include "logi/flow/lib/session/GroupSettings.hpp"

#include <algorithm>

namespace logi::flow::session {
namespace {

std::optional<lib::DecodedSettings> decodeGroupSettings(const lib::ProtocolContext& codec, const Bytes& body) {
    if (body.size() > 4096)
        return {};
    const auto packet = lib::parseFarsPacketResult(body);
    if (!packet || packet.value().klass != "SettingsPacket")
        return {};
    const auto decoded = codec.settings(packet.value().payload);
    return decoded ? std::optional(decoded.value()) : std::nullopt;
}

}

GroupRemoval GroupRemoval::begin(std::vector<std::string> ids, Bytes body, Clock::time_point now) {
    return {std::move(ids), std::move(body), now + kGroupRemovalGrace};
}

void GroupRemoval::merge(const lib::ProtocolIdentity& identity, std::span<const std::string> ids,
                         const SettingsRemovalApplied& change, Clock::time_point now) {
    for (const auto& id : ids)
        if (std::ranges::find(peerIds, id) == peerIds.end())
            peerIds.push_back(id);
    const auto codec = lib::ProtocolContext::create(identity);
    const auto previous = codec ? decodeGroupSettings(codec.value(), localBody) : std::nullopt;
    const auto incoming = codec ? decodeGroupSettings(codec.value(), change.localBody) : std::nullopt;
    if (change.localGroup || (incoming && (!previous || incoming->counter > previous->counter)))
        localBody = change.localBody;
    deadline = std::max(deadline, now + kGroupRemovalGrace);
}

std::optional<PeerGroupState> GroupRemoval::prepareCommit(const lib::ProtocolIdentity& identity,
                                                          const PeerGroupState& saved, Clock::time_point now) {
    if (now < deadline)
        return {};
    auto next = saved;
    static_cast<void>(removeSavedGroupPeers(next, peerIds));
    const auto codec = lib::ProtocolContext::create(identity);
    if (auto applied = codec ? decodeGroupSettings(codec.value(), localBody) : std::nullopt) {
        clearRemovedGroupRows(*applied, next.removedPeers);
        localBody = codec.value().settingsTableBody(*applied).valueOr(localBody);
        for (auto& peer : next.peers)
            peer.settingsCounter = applied->counter;
    }
    return next;
}

GroupSettingsDecision reconcileGroupSettings(const lib::DecodedSettings& current,
                                             const lib::DecodedSettings& incoming) {
    if (incoming.counter < current.counter)
        return GroupSettingsDecision::Stale;
    if (incoming.counter > current.counter)
        return GroupSettingsDecision::Accept;
    const auto& a = current.preferences;
    const auto& b = incoming.preferences;
    if (a.layout != b.layout || a.on != b.on || a.ctrlKey != b.ctrlKey || a.copyPaste != b.copyPaste ||
        a.dragDrop != b.dragDrop || a.hotCorners != b.hotCorners || a.keyboardLink != b.keyboardLink ||
        current.keyboardIdentity != incoming.keyboardIdentity || current.rows.size() != incoming.rows.size())
        return GroupSettingsDecision::Conflict;
    for (const auto& row : current.rows) {
        const auto other = std::ranges::find(incoming.rows, row.channel, &lib::SettingsRow::channel);
        if (other == incoming.rows.end() || row.hostName != other->hostName || row.enabled != other->enabled ||
            row.keyboardChannel != other->keyboardChannel || row.isCompact != other->isCompact)
            return GroupSettingsDecision::Conflict;
    }
    return GroupSettingsDecision::Accept;
}

bool removeSavedGroupPeers(PeerGroupState& group, std::span<const std::string> ids) {
    bool changed = false;
    for (const auto& id : ids) {
        const auto found = std::ranges::find(group.peers, id, &PeerState::peerId);
        if (found == group.peers.end())
            continue;
        auto removed = std::move(*found);
        group.peers.erase(found);
        std::erase_if(group.removedPeers, [&](const auto& peer) {
            return peer.peerId == removed.peerId || peer.peerAddress == removed.peerAddress ||
                   peer.peerHostName == removed.peerHostName;
        });
        group.removedPeers.push_back(std::move(removed));
        changed = true;
    }
    if (!std::ranges::any_of(group.peers, [&](const auto& peer) {
            return peer.peerId == group.preferredPeerId ||
                   (group.preferredPeerId.empty() && group.preferredPeerChannel == peer.peerChannel);
        })) {
        group.preferredPeerId = group.peers.empty() ? "" : group.peers.front().peerId;
        group.preferredPeerChannel =
            group.peers.empty() ? std::nullopt : std::optional(group.peers.front().peerChannel);
    }
    return changed;
}

void clearRemovedGroupRows(lib::DecodedSettings& table, std::span<const PeerState> removedPeers) {
    for (auto& row : table.rows) {
        if (!row.hostName.empty() && std::ranges::any_of(removedPeers, [&](const auto& peer) {
                return row.channel == peer.peerChannel && row.hostName == peer.peerHostName;
            }))
            row.hostName.clear();
    }
}

SettingsBroadcastResult broadcastGroupSettings(std::span<FlowSession* const> recipients, const Bytes& body) {
    if (recipients.empty() || std::ranges::find(recipients, nullptr) != recipients.end())
        return {0, core::Error(core::ErrorCode::InvalidArgument, "invalid Settings broadcast recipients")};
    SettingsBroadcastResult result;
    for (auto* session : recipients) {
        const auto sent = session->sendSettingsSnapshot(body);
        if (!sent || !sent.value()) {
            result.failure =
                sent ? core::Error(core::ErrorCode::Io, "failed to queue Settings broadcast") : sent.error();
            break;
        }
        ++result.queued;
    }
    return result;
}

std::vector<std::string> groupRemovalPeerIds(std::span<const PeerState> peers, const SettingsRemovalApplied& change) {
    std::vector<std::string> ids;
    for (const auto& peer : peers) {
        if (change.localGroup || std::ranges::any_of(change.removedRows, [&](const auto& row) {
                return row.channel == peer.peerChannel && row.hostName == peer.peerHostName && !row.hostName.empty();
            }))
            ids.push_back(peer.peerId);
    }
    return ids;
}

core::Result<bool> placeHorizontalGroupPeer(lib::DecodedSettings& table, const SettingsPeerContext& target,
                                            const PeerState& other, bool requireOther, bool right) {
    const auto findHost = [&](std::uint32_t channel, const std::string& name) {
        return std::ranges::find_if(table.rows, [&](const auto& row) {
            return row.channel == channel && row.hostName == name && !name.empty();
        });
    };
    const auto localRow = findHost(target.localChannel, target.localHostName);
    const auto peerRow = findHost(target.peerChannel, target.peerHostName);
    const auto otherRow = findHost(other.peerChannel, other.peerHostName);
    if (table.preferences.layoutKind() != lib::SettingsLayout::Horizontal || table.rows.size() != 3 ||
        localRow == table.rows.end() || peerRow == table.rows.end() || localRow == peerRow || otherRow == localRow ||
        otherRow == peerRow || (requireOther && otherRow == table.rows.end()))
        return core::Error(core::ErrorCode::Protocol, "verified horizontal peer layout unavailable");
    if (otherRow == table.rows.end()) {
        if ((localRow < peerRow) == right)
            return false;
        std::iter_swap(localRow, peerRow);
        return true;
    }
    const auto left = right ? otherRow : peerRow;
    const auto rightRow = right ? peerRow : otherRow;
    if (left == table.rows.begin() && localRow == left + 1)
        return false;
    table.rows = {*left, *localRow, *rightRow};
    return true;
}

}
