#include "logi/flow/cli/AdvertiseCommand.hpp"
#include "logi/flow/cli/CliClipboard.hpp"
#include "logi/flow/cli/CliClipboardAdapter.hpp"
#include "logi/flow/cli/ControlDispatcher.hpp"
#include "logi/flow/cli/ControlSwitchRequest.hpp"
#include "logi/flow/cli/PeerDaemonInternal.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <ranges>
#include <sstream>

namespace logi::flow::cli {
namespace {
using namespace std::chrono_literals;
namespace s = session;
namespace w = lib;

std::string sanitizeStatusToken(std::string value) {
    std::ranges::replace_if(value, [](unsigned char ch) { return ch <= ' ' || ch == 127; }, '_');
    return value;
}
}

Bytes PeerDaemon::Impl::status() {
    auto entrySessionFrames = [](const Entry& entry) noexcept {
        return static_cast<int>(entry.connection && entry.connection->protocol
                                    ? entry.connection->protocol->snapshot().frames
                                    : entry.lastFrames);
    };
    auto entrySessionKeyId = [](const Entry& entry) {
        return entry.connection && entry.connection->protocol ? entry.connection->protocol->sessionKeyId() : Bytes{};
    };
    static const PersistedPeerState kEmptyPeer{};
    static const PeerFlowState kEmptyFlow{};
    static const ClipboardSyncState kEmptyClipboard{};
    static const Bytes kEmptyKeyId{};

    const Entry* primary = selected();
    const std::string primaryHost = primary ? sanitizeStatusToken(primary->peer.peerHostName) : std::string{};
    const Bytes primaryKeyId = primary ? entrySessionKeyId(*primary) : kEmptyKeyId;
    const PersistedPeerState primaryPeer = [&]() {
        if (!primary)
            return kEmptyPeer;
        auto copy = primary->peer;
        copy.peerHostName = primaryHost;
        return copy;
    }();

    std::ostringstream result;
    result << formatControlStatusBody({
                  .peerState = primaryPeer,
                  .adState = advertising,
                  .peerFlow = primary ? primary->flow : kEmptyFlow,
                  .clipboardState = primary && primary->connection ? primary->connection->clipboard : kEmptyClipboard,
                  .daemonStart = started,
                  .localChannel = config.localChannel,
                  .flowServiceEnabled = enabled,
                  .isConnected = primary && connected(*primary),
                  .sessionReadyForUnpair = primary && ready(*primary),
                  .peerHostName = primaryHost,
                  .peerChannelKnown = primary && primary->peer.valid,
                  .peerChannel = primary ? primary->peer.peerChannel : 0,
                  .sessionFrames = primary ? entrySessionFrames(*primary) : 0,
                  .sessionKeyId = primaryKeyId,
              })
           << " protocolVersion=2 capabilities=multi-peer daemonInstance=" << instance
           << " selectedPeerId=" << (primary ? primary->peer.peerId : "") << " handoffPeerId=" << handoffPeer
           << " handoffConnection=" << handoffConnection << " handoffRequestId=" << handoffRequest
           << " settingsConflict=" << (settingsConflict ? 1 : 0) << " pairingPeerId=" << pairingResultId
           << " handoffPending=" << (handoffPending ? 1 : 0)
           << " removalPending=" << (removal && !removal->result ? 1 : 0)
           << " flowMouseLocal=" << (mouseLocal ? (*mouseLocal ? "1" : "0") : "unknown")
           << " peerCount=" << entries.size();

    std::map<std::string, bool> horizontalSides;
    for (const auto& [id, entry] : entries) {
        if (ready(*entry)) {
            if (const auto right = entry->connection->protocol->horizontalPeerOnRight())
                horizontalSides.emplace(id, *right);
        }
    }

    if (horizontalSides.size() == 2 && horizontalSides.begin()->second == horizontalSides.rbegin()->second)
        horizontalSides.clear();

    unsigned index = 0;
    for (const auto& [id, entry] : entries) {
        const std::string prefix = "peer" + std::to_string(index++) + ".";
        const auto host = sanitizeStatusToken(entry->peer.peerHostName);
        result << " " << prefix << "id=" << id << " " << prefix << "host=" << host << " " << prefix
               << "hostHex=" << w::bytesToHex(entry->peer.peerHostName) << " " << prefix
               << "address=" << entry->peer.peerAddress << " " << prefix
               << "channel=" << (entry->peer.valid ? std::to_string(entry->peer.peerChannel) : "unknown") << " "
               << prefix << "paired=" << (entry->peer.valid && entry->peer.confirmed ? 1 : 0) << " " << prefix
               << "connected=" << (connected(*entry) ? 1 : 0) << " " << prefix << "ready=" << (ready(*entry) ? 1 : 0)
               << " " << prefix << "enabled=" << (entry->peer.enabled ? "true" : "false") << " " << prefix
               << "connection=" << entry->lastConnection;
        if (const auto side = horizontalSides.find(id); side != horizontalSides.end())
            result << " " << prefix << "horizontalSide=" << (side->second ? "right" : "left");
        if (entry->suppressed)
            result << " " << prefix << "lastError=removal-persistence-failed";
        appendPeerSessionStatusFields(result, prefix, entrySessionFrames(*entry), entrySessionKeyId(*entry),
                                      entry->connection ? entry->connection->clipboard : kEmptyClipboard, entry->flow);
        result << " " << prefix << "ackRequestId=" << (entry->connection ? entry->connection->ackRequest : 0);
    }
    return result.str() + "\n";
}

PeerDaemon::Impl::Entry* PeerDaemon::Impl::target(const Args& tokens, bool requireConnection, std::string* message) {
    for (const std::string_view key : {"peer-id=", "connection=", "request-id="}) {
        const auto count = std::ranges::count_if(tokens, [&](const auto& arg) { return arg.starts_with(key); });
        if (count > 1 || std::ranges::find(tokens, key) != tokens.end()) {
            *message = "error invalid/duplicate peer selector\n";
            return nullptr;
        }
    }
    const auto id = tokenValue(tokens, "peer-id");
    Entry* entry = nullptr;
    if (!id.empty()) {
        if (const auto found = entries.find(id); found != entries.end())
            entry = found->second.get();
    } else if (entries.size() == 1) {
        entry = entries.begin()->second.get();
    } else {
        *message = "error ambiguous peer; pass peer-id\n";
        return nullptr;
    }
    if (!entry || entry->discard) {
        *message = "error unknown peer-id\n";
        return nullptr;
    }
    const auto generationText = tokenValue(tokens, "connection");
    if (!generationText.empty()) {
        const auto expected = peer_daemon_detail::parseUnsignedToken(generationText);
        if (!expected || !entry->connection || entry->connection->generation != *expected) {
            *message = "error stale peer connection\n";
            return nullptr;
        }
    } else if (requireConnection && entries.size() > 1) {
        *message = "error connection generation required\n";
        return nullptr;
    }
    if (requireConnection && (!entry->connection || !entry->connection->protocol || !connected(*entry))) {
        *message = "error peer has no active Flow session\n";
        return nullptr;
    }
    return entry;
}

ControlReply PeerDaemon::Impl::advertise(const Args& tokens) {
    Bytes parseError;
    const auto request = parseAdvertiseRequest(tokens, &parseError);
    if (!request)
        return parseError;
    if (removal && !removal->result)
        return Bytes("error a topology removal is in progress\n");
    if (request->mode == AdvertiseMode::Stop) {
        candidateAuthorized = false;
        pairingUntil = {};
        discoveryPairingUntil = {};
        advertising.untilMs = 0;
        advertising.pairAdvertise = false;
        if (!candidateId.empty()) {
            if (auto it = entries.find(candidateId); it != entries.end()) {
                if (it->second->connection)
                    it->second->connection->draining = true;
                else
                    eraseCandidate(*it->second);
            }
        }
        return Bytes("ok advertising=0 pairing=0\n");
    }
    const bool add = std::ranges::find(tokens, "add") != tokens.end() || request->forcePair || request->postRemove ||
                     entries.empty();
    if (!add) {
        for (auto& [id, entry] : entries) {
            if (!request->peerAddress.empty() && entry->peer.peerAddress != request->peerAddress)
                continue;
            if (legacyGuard)
                return Bytes("error removal guard active; verify remote removal and pair explicitly\n");
            if (services.presence)
                services.presence(entry->peer.peerAddress);
            entry->reconnect.savedPeerReconnectEnabled = !config.noReconnect;
            entry->nextConnect = now.monotonic;
        }
        advertising.untilMs = elapsedMs(started) + request->durationMs;
        return Bytes("ok advertising=1 pairing=0 presence=1\n");
    }
    if (!candidateId.empty() || entries.size() >= 2)
        return Bytes("error pairing already in progress or two-peer capacity reached\n");
    const auto address = request->peerAddress.empty() ? config.peerAddress : request->peerAddress;
    if (!address.empty() && byAddress(address))
        return Bytes("error peer already saved; remove that specific peer before re-pairing\n");
    if (!address.empty() && (!validIpOrAny(address) || isAnyAddress(address)))
        return Bytes("error pairing requires a specific IPv4 address\n");
    const auto previousAddress = pairingAddress;
    pairingResultId.clear();
    pairingAddress = address;
    candidateAuthorized = true;
    pairingUntil = now.monotonic + std::chrono::milliseconds(request->durationMs);
    advertising.untilMs = elapsedMs(started) + request->durationMs;
    advertising.pairAdvertise = true;
    if (!address.empty()) {
        if (!candidate(address)) {
            candidateAuthorized = false;
            advertising.untilMs = 0;
            advertising.pairAdvertise = false;
            pairingAddress = previousAddress;
            return Bytes("error failed to allocate pairing candidate\n");
        }
        if (services.presence)
            services.presence(address);
    }
    return Bytes("ok advertising=1 pairing=1 additive=1 peer-id=") + candidateId + "\n";
}

ControlReply PeerDaemon::Impl::remove(Entry& targetEntry) {
    if ((removal && !removal->result) || !candidateId.empty())
        return Bytes("error another topology operation is in progress\n");
    if (settingsConflict)
        return Bytes("error conflicting device Settings; removal refused\n");
    if (!targetEntry.peer.valid || !targetEntry.peer.confirmed)
        return Bytes("error target is not a confirmed peer\n");
    const auto current = decodeSettings(settingsBody);
    const auto codec = w::ProtocolContext::create(identity);
    if (!current || !codec)
        return Bytes("error complete device Settings unavailable\n");

    const auto localRow = std::ranges::find_if(current->rows, [&](const auto& candidateRow) {
        return candidateRow.channel == static_cast<std::uint32_t>(config.localChannel) &&
               candidateRow.hostName == config.localHostName;
    });
    if (localRow == current->rows.end())
        return Bytes("error saved peers and device topology disagree\n");
    for (const auto& peer : saved.peers) {
        const auto row = std::ranges::find_if(
            current->rows, [&](const auto& candidateRow) { return candidateRow.channel == peer.peerChannel; });
        if (row == current->rows.end() || (!row->hostName.empty() && row->hostName != peer.peerHostName))
            return Bytes("error saved peers and device topology disagree\n");
    }
    const auto targetRow = std::ranges::find_if(
        current->rows, [&](const auto& candidateRow) { return candidateRow.channel == targetEntry.peer.peerChannel; });
    if (targetRow == current->rows.end())
        return Bytes("error saved peers and device topology disagree\n");
    if (targetRow->hostName.empty()) {
        if (targetEntry.connection)
            return Bytes("error saved peers and device topology disagree\n");
        auto value = saved;
        const auto found = std::ranges::find(value.peers, targetEntry.peer.peerId, &PersistedPeerState::peerId);
        if (found == value.peers.end())
            return Bytes("error peer is not saved\n");
        auto removedPeer = *found;
        value.peers.erase(found);
        std::erase_if(value.removedPeers, [&](const auto& peer) {
            return peer.peerId == removedPeer.peerId || peer.peerAddress == removedPeer.peerAddress ||
                   peer.peerHostName == removedPeer.peerHostName;
        });
        value.removedPeers.push_back(std::move(removedPeer));
        if (!std::ranges::any_of(value.peers, [&](const auto& peer) {
                return peer.peerId == value.preferredPeerId ||
                       (value.preferredPeerId.empty() && value.preferredPeerChannel == peer.peerChannel);
            })) {
            value.preferredPeerId = value.peers.empty() ? "" : value.peers.front().peerId;
            value.preferredPeerChannel =
                value.peers.empty() ? std::nullopt : std::optional(value.peers.front().peerChannel);
        }
        if (!commit(std::move(value)))
            return Bytes("error failed to persist peer removal\n");
        targetEntry.suppressed = true;
        targetEntry.discard = true;
        targetEntry.reconnect.reconnectEnabled = targetEntry.reconnect.savedPeerPresenceEnabled =
            targetEntry.reconnect.savedPeerReconnectEnabled = false;
        out << "peer[" << targetEntry.peer.peerId
            << "] removed stale offline peer already absent from device Settings\n";
        return Bytes("ok peer removed peer-id=") + targetEntry.peer.peerId + " remoteConfirmed=0 recipients=0\n";
    }
    const auto bodies =
        codec.value().hostRemovalBodies(*current, config.localHostName, static_cast<std::uint32_t>(config.localChannel),
                                        targetEntry.peer.peerHostName, targetEntry.peer.peerChannel);
    if (!bodies)
        return Bytes("error ") + bodies.error().message() + "\n";
    std::vector<Connection*> recipients;
    for (const auto& [id, entry] : entries) {
        if (!entry->connection)
            continue;
        auto& c = *entry->connection;
        if (!connected(*entry) || !ready(*entry) || c.writer->failed() ||
            c.writer->pendingBytes() > std::size_t{64} * 1024 * 1024 - 8192)
            return Bytes("error a peer transport cannot accept the removal broadcast\n");
        recipients.push_back(&c);
    }
    if (recipients.empty())
        return Bytes("error no established connection for native removal; saved peers retained\n");

    unsigned queued = 0;
    for (auto* c : recipients) {
        const auto sent = c->protocol->sendSettingsSnapshot(bodies.value().broadcastBody);
        if (!sent || !sent.value()) {
            settingsConflict = queued != 0;
            return queued == 0
                       ? Bytes("error removal not queued; saved peers retained\n")
                       : Bytes("error partial removal broadcast; remote state unconfirmed; saved peers retained\n");
        }
        ++queued;
    }
    out << "peer[" << targetEntry.peer.peerId << "] local unpair requested for " << targetEntry.peer.peerAddress
        << '\n';
    removal = std::make_shared<Removal>(Removal{
        targetEntry.peer.peerId,
        {targetEntry.peer.peerId},
        bodies.value().localBody,
        now.monotonic + 250ms,
        queued,
        {},
    });
    suppressRemoved();
    const auto pending = removal;
    return PendingControlReply{
        .expiresAt = now.monotonic + 12s,
        .poll = [pending](Clock::time_point) { return pending->result; },
    };
}

void PeerDaemon::Impl::suppressRemoved() {
    for (auto& [id, entry] : entries) {
        if (entry->connection && entry->connection->protocol)
            entry->connection->protocol->holdSettingsEdits(true);
        if (std::ranges::find(removal->peerIds, id) == removal->peerIds.end())
            continue;
        entry->suppressed = true;
        entry->reconnect.reconnectEnabled = entry->reconnect.savedPeerReconnectEnabled =
            entry->reconnect.savedPeerPresenceEnabled = false;
        if (entry->connection) {
            auto& c = *entry->connection;
            c.removal = c.draining = true;
            c.closeAfter = removal->deadline;
            resetClipboardSession(c.clipboard);
            if (services.cancelSwitches)
                services.cancelSwitches(id, c.generation);
        }
        if (handoffPeer == id) {
            handoffPending = false;
            handoffPeer.clear();
            handoffConnection = handoffRequest = 0;
        }
    }
}

void PeerDaemon::Impl::stageReceivedRemovals() {
    for (auto& change : std::exchange(receivedRemovals, {})) {
        std::vector<std::string> ids;
        for (const auto& peer : saved.peers) {
            if (change.localGroup || std::ranges::any_of(change.removedRows, [&](const auto& row) {
                    return row.channel == peer.peerChannel && row.hostName == peer.peerHostName &&
                           !row.hostName.empty();
                }))
                ids.push_back(peer.peerId);
        }
        if (change.localGroup) {
            for (const auto& [id, entry] : entries)
                if (std::ranges::find(ids, id) == ids.end())
                    ids.push_back(id);
            candidateId.clear();
            candidateAuthorized = false;
            advertising.untilMs = 0;
            advertising.pairAdvertise = false;
        }
        if (removal && !removal->result) {
            for (const auto& id : ids)
                if (std::ranges::find(removal->peerIds, id) == removal->peerIds.end())
                    removal->peerIds.push_back(id);
            const auto old = decodeSettings(removal->localBody);
            const auto incoming = decodeSettings(change.localBody);
            if (change.localGroup || (incoming && (!old || incoming->counter > old->counter)))
                removal->localBody = change.localBody;
            removal->deadline = std::max(removal->deadline, now.monotonic + 250ms);
        } else {
            removal = std::make_shared<Removal>(Removal{
                {},
                std::move(ids),
                change.localBody,
                now.monotonic + 250ms,
                0,
                {},
            });
        }
        suppressRemoved();
    }
}

void PeerDaemon::Impl::finishRemoval() {
    if (!removal || removal->result || now.monotonic < removal->deadline)
        return;
    auto value = saved;
    for (const auto& id : removal->peerIds) {
        const auto found = std::ranges::find(value.peers, id, &PersistedPeerState::peerId);
        if (found == value.peers.end())
            continue;
        auto removedPeer = *found;
        value.peers.erase(found);
        std::erase_if(value.removedPeers, [&](const auto& peer) {
            return peer.peerId == removedPeer.peerId || peer.peerAddress == removedPeer.peerAddress ||
                   peer.peerHostName == removedPeer.peerHostName;
        });
        value.removedPeers.push_back(std::move(removedPeer));
    }
    if (!std::ranges::any_of(value.peers, [&](const auto& peer) {
            return peer.peerId == value.preferredPeerId ||
                   (value.preferredPeerId.empty() && value.preferredPeerChannel == peer.peerChannel);
        })) {
        value.preferredPeerId = value.peers.empty() ? "" : value.peers.front().peerId;
        value.preferredPeerChannel =
            value.peers.empty() ? std::nullopt : std::optional(value.peers.front().peerChannel);
    }
    auto applied = decodeSettings(removal->localBody);
    if (applied) {
        for (auto& row : applied->rows) {
            if (!row.hostName.empty() && std::ranges::any_of(value.removedPeers, [&](const auto& old) {
                    return row.channel == old.peerChannel && row.hostName == old.peerHostName;
                }))
                row.hostName.clear();
        }
        if (const auto codec = w::ProtocolContext::create(identity))
            removal->localBody = codec.value().settingsTableBody(*applied).valueOr(removal->localBody);
    }
    for (auto& peer : value.peers)
        if (applied)
            peer.settingsCounter = applied->counter;
    if (!commit(std::move(value))) {
        settingsConflict = true;
        removal->result = "error removal broadcast queued but primary save failed; remote state unconfirmed\n";
        err << *removal->result;
        for (auto& [id, entry] : entries)
            if (entry->connection && entry->connection->protocol)
                entry->connection->protocol->holdSettingsEdits(false);
        return;
    }
    settingsBody = removal->localBody;
    settingsConflict = false;
    if (services.saveSettings && !services.saveSettings(settingsBody))
        err << "warning: peer removal committed; device Settings cache save failed\n";
    for (auto& [id, entry] : entries) {
        if (std::ranges::find(removal->peerIds, id) != removal->peerIds.end()) {
            entry->discard = true;
            continue;
        }
        if (const auto peer = std::ranges::find(saved.peers, id, &PersistedPeerState::peerId);
            peer != saved.peers.end())
            entry->peer = *peer;
        if (entry->connection && entry->connection->protocol) {
            static_cast<void>(entry->connection->protocol->useLocalSettingsSnapshot(settingsBody));
            entry->connection->protocol->holdSettingsEdits(false);
        }
    }
    removal->result = "ok peer removed peer-id=" + removal->peerId +
                      " remoteConfirmed=0 recipients=" + std::to_string(removal->recipients) + "\n";
}

ControlReply PeerDaemon::Impl::controlScan(const Args& tokens) {
    const auto duration = tokenValue(tokens, "timeout-ms");
    auto parsed = duration.empty() ? std::optional<int>(3000) : parseInt(duration);
    if (const auto seconds = tokenValue(tokens, "seconds"); duration.empty() && !seconds.empty()) {
        const auto value = parseDouble(seconds);
        parsed = value && std::isfinite(*value) && *value > 0 && *value <= 30
                     ? std::optional(static_cast<int>(*value * 1000))
                     : std::nullopt;
    }
    if (!parsed || *parsed <= 0 || *parsed > 30000 || !services.scan)
        return Bytes("error invalid/unavailable scan\n");
    return services.scan(*parsed, std::ranges::find(tokens, "passive") == tokens.end(),
                         std::ranges::find(tokens, "debug") != tokens.end());
}

ControlReply PeerDaemon::Impl::controlServiceToggle(const std::string& verb) {
    enabled = verb == "service-enable" || verb == "enable" || verb == "flow-enable";
    if (!enabled)
        discoveryPairingUntil = {};
    if (services.setEnabled)
        services.setEnabled(enabled);
    for (auto& [id, entry] : entries)
        if (entry->connection && entry->connection->protocol)
            entry->connection->protocol->setEnabled(enabled && entry->peer.enabled);
    if (!enabled)
        handoffPending = false;
    return enabled ? Bytes("ok flowEnabled=1\n") : Bytes("ok flowEnabled=0\n");
}

ControlReply PeerDaemon::Impl::controlDeviceCommand(const std::string& verb, const Args& tokens) {
    if (verb == "device") {
        if (!services.deviceCommand)
            return Bytes("error device configuration unavailable\n");
        return services.deviceCommand(tokens);
    }
    if (services.reloadDevices)
        services.reloadDevices();
    for (auto& [id, entry] : entries) {
        if (entry->connection && entry->connection->protocol && connected(*entry)) {
            auto& protocol = *entry->connection->protocol;
            protocol.updateHostState(entry->peer, keyboardChannel, keyboardTail, identity.keyboard, keyboardSerial);
            if (settingsConflict || (!settingsBody.empty() && !protocol.useLocalSettingsSnapshot(settingsBody)))
                return Bytes("error device Settings conflict; refresh refused\n");
            if (!protocol.refreshSettings())
                return Bytes("error device mappings reloaded; peer Settings refresh incomplete\n");
        }
    }
    return Bytes("ok device mappings refreshed\n");
}

ControlReply PeerDaemon::Impl::controlPeerPlacement(Entry& entry, const Args& tokens) {
    const auto side = tokenValue(tokens, "side");
    if ((side != "left" && side != "right") || entries.empty() || entries.size() > 2 ||
        tokenValue(tokens, "connection").empty() || !entry.peer.confirmed || !ready(entry) || handoffPending ||
        settingsConflict || !candidateId.empty() || (removal && !removal->result) || !receivedRemovals.empty())
        return Bytes("error horizontal placement unavailable\n");
    const bool placeRight = side == "right";
    if (entries.size() == 1) {
        const auto placed = entry.connection->protocol->setHorizontalPeerOnRight(placeRight);
        if (!placed)
            return Bytes("error ") + placed.error().message() + "\n";
        return Bytes("ok horizontal placement queued\n");
    }
    Entry* other = nullptr;
    for (auto& [id, candidate] : entries) {
        if (candidate.get() != &entry)
            other = candidate.get();
    }
    if (!other)
        return Bytes("error horizontal placement unavailable\n");
    constexpr std::size_t kMaxPendingBytes = std::size_t{64} * 1024 * 1024 - 8192;
    if (entry.connection->writer->failed() || entry.connection->writer->pendingBytes() > kMaxPendingBytes)
        return Bytes("error horizontal placement unavailable\n");
    const bool otherReady = other->connection != nullptr;
    if (otherReady && (!connected(*other) || !ready(*other) || other->connection->writer->failed() ||
                       other->connection->writer->pendingBytes() > kMaxPendingBytes))
        return Bytes("error horizontal placement unavailable\n");
    auto table = entry.connection->protocol->horizontalSettingsSnapshot();
    if (!table)
        return Bytes("error verified horizontal peer layout unavailable\n");
    if (otherReady) {
        const auto otherTable = other->connection->protocol->horizontalSettingsSnapshot();
        if (!otherTable)
            return Bytes("error verified horizontal peer layout unavailable\n");
        if (otherTable->counter > table->counter)
            table = *otherTable;
    }
    const auto localIt = std::ranges::find_if(table->rows, [&](const auto& row) {
        return row.channel == static_cast<std::uint32_t>(config.localChannel) && row.hostName == config.localHostName;
    });
    const auto peerIt = std::ranges::find_if(table->rows, [&](const auto& row) {
        return row.channel == entry.peer.peerChannel && row.hostName == entry.peer.peerHostName;
    });
    const auto otherIt = std::ranges::find_if(table->rows, [&](const auto& row) {
        return row.channel == other->peer.peerChannel && row.hostName == other->peer.peerHostName &&
               !row.hostName.empty();
    });
    if (localIt == table->rows.end() || peerIt == table->rows.end() || (otherReady && otherIt == table->rows.end()))
        return Bytes("error verified horizontal peer layout unavailable\n");
    if (otherIt != table->rows.end()) {
        const auto localRow = *localIt;
        const auto peerRow = *peerIt;
        const auto otherRow = *otherIt;
        std::vector<w::SettingsRow> desired = placeRight ? std::vector<w::SettingsRow>{otherRow, localRow, peerRow}
                                                         : std::vector<w::SettingsRow>{peerRow, localRow, otherRow};
        const bool unchanged = table->rows.size() == desired.size() && table->rows[0].channel == desired[0].channel &&
                               table->rows[1].channel == desired[1].channel &&
                               table->rows[2].channel == desired[2].channel;
        if (unchanged)
            return Bytes("ok horizontal placement queued\n");
        table->rows = std::move(desired);
    } else {
        const auto localIndex = localIt - table->rows.begin();
        const auto peerIndex = peerIt - table->rows.begin();
        if ((localIndex < peerIndex) == placeRight)
            return Bytes("ok horizontal placement queued\n");
        std::swap(table->rows[static_cast<std::size_t>(localIndex)], table->rows[static_cast<std::size_t>(peerIndex)]);
    }
    std::uint32_t revision = std::max(
        {table->counter, entry.connection->protocol->snapshot().lastSettingsCounter, entry.peer.settingsCounter});
    if (otherReady)
        revision = std::max(
            {revision, other->connection->protocol->snapshot().lastSettingsCounter, other->peer.settingsCounter});
    if (const auto retained = decodeSettings(settingsBody))
        revision = std::max(revision, retained->counter);
    if (revision == std::numeric_limits<std::uint32_t>::max())
        return Bytes("error Settings revision exhausted\n");
    table->counter = revision + 1;
    table->senderChannel = static_cast<std::uint32_t>(config.localChannel);
    const auto codec = w::ProtocolContext::create(identity);
    if (!codec)
        return Bytes("error ") + codec.error().message() + "\n";
    const auto body = codec.value().settingsTableBody(*table);
    if (!body)
        return Bytes("error ") + body.error().message() + "\n";
    std::vector<Connection*> recipients{entry.connection.get()};
    if (otherReady)
        recipients.push_back(other->connection.get());
    unsigned queued = 0;
    for (auto* c : recipients) {
        const auto sent = c->protocol->sendSettingsSnapshot(body.value());
        if (!sent || !sent.value()) {
            if (queued != 0)
                settingsConflict = true;
            return Bytes("error ") +
                   (sent ? std::string("failed to queue horizontal placement") : sent.error().message()) + "\n";
        }
        ++queued;
    }
    for (auto* c : recipients)
        static_cast<void>(c->protocol->useLocalSettingsSnapshot(body.value()));
    rememberSettings(*entry.connection, body.value());
    return Bytes("ok horizontal placement queued\n");
}

ControlReply PeerDaemon::Impl::controlPeerToggle(Entry& entry, bool on) {
    if (!connected(entry)) {
        auto value = saved;
        const auto found = std::ranges::find(value.peers, entry.peer.peerId, &PersistedPeerState::peerId);
        if (found == value.peers.end())
            return Bytes("error peer is not saved\n");
        found->enabled = on;
        if (!commit(std::move(value)))
            return Bytes("error failed to persist peer enabled state\n");
        entry.peer.enabled = on;
    } else {
        if (settingsConflict)
            return Bytes("error conflicting device Settings; explicit edit refused\n");
        if (!settingsBody.empty() && !entry.connection->protocol->useLocalSettingsSnapshot(settingsBody))
            return Bytes("error stale/incompatible device Settings; peer edit refused\n");
        const auto result = entry.connection->protocol->updatePeerSettings(on);
        if (!result)
            return Bytes("error failed to update peer Settings: ") + result.error().message() + "\n";
        if (result.value() == s::PeerSettingsOutcome::AppliedButNotPersisted)
            return Bytes("error peer Settings sent but persistence failed\n");
    }
    return on ? Bytes("ok peer enabled\n") : Bytes("ok peer disabled\n");
}

ControlReply PeerDaemon::Impl::controlSwitch(Entry& entry, const Args& tokens) {
    auto& connection = *entry.connection;
    if (!enabled || !entry.peer.enabled || !entry.peer.confirmed || !ready(entry))
        return Bytes("error destination is disabled or not ready\n");
    if (handoffPending)
        return Bytes("error another host switch is awaiting acknowledgement\n");
    std::string message;
    auto request = parseControlSwitchRequest(tokens, &message);
    if (!request)
        return Bytes("error ") + message + "\n";
    const auto requestText = tokenValue(tokens, "request-id");
    const auto tag = requestText.empty() ? std::optional<std::uint64_t>(connection.request + 1)
                                         : peer_daemon_detail::parseUnsignedToken(requestText);
    if (!tag || *tag == 0)
        return Bytes("error invalid switch request-id\n");
    connection.request = *tag;
    connection.hidPolicy = request->hid;
    handoffPeer = entry.peer.peerId;
    handoffConnection = connection.generation;
    handoffRequest = *tag;
    handoffPending = true;
    handoffDeadline = now.monotonic + 5s;
    const auto sent = connection.protocol->submitSwitch(
        {
            .direction = request->direction,
            .position = static_cast<float>(request->position),
            .count = request->count,
            .adaptiveRetry = request->adaptiveRetry,
            .notBefore = {},
            .tag = *tag,
        },
        now);
    if (!sent || sent.value() == s::SwitchSubmission::TransportRejected) {
        handoffPending = false;
        handoffPeer.clear();
        return Bytes("error failed to queue host switch\n");
    }
    return Bytes("ok switch requested peer-id=") + entry.peer.peerId +
           " connection=" + std::to_string(connection.generation) + " request-id=" + std::to_string(*tag) + "\n";
}

ControlReply PeerDaemon::Impl::controlClipboard(Entry& entry, const Args& tokens) {
    auto& connection = *entry.connection;
    if (!enabled || !entry.peer.enabled || !entry.peer.confirmed || !ready(entry))
        return Bytes("error clipboard destination is not enabled/paired\n");
    const auto expectedClipboard = tokenValue(tokens, "clipboardId");
    if (!expectedClipboard.empty() && std::ranges::find(tokens, "pull") != tokens.end()) {
        const auto& clipboard = connection.clipboard;
        const auto& actual =
            clipboard.remoteFileClipboardId.empty() ? clipboard.remoteClipboardId : clipboard.remoteFileClipboardId;
        if (expectedClipboard != actual)
            return Bytes("error stale clipboard selection\n");
    }

    const auto reply = handleClipboardControl(tokens, connection.clipboard, out);
    const auto qualify = [&](Bytes bytes) {
        if (!bytes.empty() && bytes.back() == '\n')
            bytes.pop_back();
        return bytes + " peer-id=" + entry.peer.peerId + " connection=" + std::to_string(connection.generation) + "\n";
    };
    if (const auto* bytes = std::get_if<Bytes>(&reply))
        return qualify(*bytes);
    if (const auto* pending = std::get_if<PendingControlReply>(&reply))
        return *pending;
    std::string clipboardMessage;
    if (std::get<ControlAction>(reply) == ControlAction::AdvertiseClipboardFiles)
        return qualify(sendClipboardFileControlFrames(*connection.writer, connection.protocol->sessionKeyId(),
                                                      connection.protocol->sessionKey(), config.localHostName,
                                                      connection.clipboard, tokens, &clipboardMessage));
    return qualify(sendClipboardControlFrames(*connection.writer, connection.protocol->sessionKeyId(),
                                              connection.protocol->sessionKey(), config.localHostName,
                                              connection.clipboard, tokens, &clipboardMessage));
}

ControlReply PeerDaemon::Impl::control(const Args& tokens) {
    if (tokens.empty() || tokens.front() == "status")
        return status();
    const auto& verb = tokens.front();
    if (verb == "advertise")
        return advertise(tokens);
    if (verb == "scan")
        return controlScan(tokens);
    if (removal && !removal->result &&
        (verb == "device" || verb == "reload-devices" || verb == "refresh-devices" || verb == "peer-enable" ||
         verb == "peer-disable"))
        return Bytes("error a topology removal is in progress\n");
    if (verb == "service-enable" || verb == "enable" || verb == "flow-enable" || verb == "service-disable" ||
        verb == "disable" || verb == "flow-disable")
        return controlServiceToggle(verb);
    if (verb == "device" || verb == "reload-devices" || verb == "refresh-devices")
        return controlDeviceCommand(verb, tokens);
    if (verb != "switch" && verb != "peer-enable" && verb != "peer-disable" && verb != "unpair" &&
        verb != "clipboard" && verb != "clip" && verb != "peer-place")
        return Bytes("error unknown command\n");

    std::string message;
    const bool requireConnection = verb == "switch" || verb == "clipboard" || verb == "clip" || verb == "peer-place";
    auto* entry = target(tokens, requireConnection, &message);
    if (!entry)
        return message;
    if (verb == "unpair")
        return remove(*entry);
    if (verb == "peer-place")
        return controlPeerPlacement(*entry, tokens);
    if (verb == "peer-enable" || verb == "peer-disable")
        return controlPeerToggle(*entry, verb == "peer-enable");
    if (verb == "switch")
        return controlSwitch(*entry, tokens);
    return controlClipboard(*entry, tokens);
}

}
