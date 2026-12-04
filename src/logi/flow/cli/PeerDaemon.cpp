// SPDX-License-Identifier: GPL-2.0-or-later

#include "logi/flow/cli/CliClipboardAdapter.hpp"
#include "logi/flow/cli/PairingCompletionPolicy.hpp"
#include "logi/flow/cli/PeerDaemonInternal.hpp"

#include <sys/socket.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <filesystem>
#include <poll.h>
#include <ranges>
#include <set>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace logi::flow::cli {
namespace {
namespace s = session;
namespace w = lib;
using namespace std::chrono_literals;
}  // namespace

namespace peer_daemon_detail {

std::optional<std::uint64_t> parseUnsignedToken(const std::string& text) {
    std::uint64_t value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    if (text.empty() || result.ec != std::errc{} || result.ptr != text.data() + text.size())
        return {};
    return value;
}

std::string makeRandomHexId() {
    std::string error;
    return w::bytesToHex(w::randomBytes(16, &error));
}

bool sameDecodedSettings(const w::DecodedSettings& a, const w::DecodedSettings& b) {
    if (a.preferences.layout != b.preferences.layout || a.preferences.on != b.preferences.on ||
        a.preferences.ctrlKey != b.preferences.ctrlKey || a.preferences.copyPaste != b.preferences.copyPaste ||
        a.preferences.dragDrop != b.preferences.dragDrop || a.preferences.hotCorners != b.preferences.hotCorners ||
        a.preferences.keyboardLink != b.preferences.keyboardLink || a.keyboardIdentity != b.keyboardIdentity ||
        a.rows.size() != b.rows.size())
        return false;
    for (const auto& row : a.rows) {
        const auto other = std::ranges::find(b.rows, row.channel, &w::SettingsRow::channel);
        if (other == b.rows.end() || row.hostName != other->hostName || row.enabled != other->enabled ||
            row.keyboardChannel != other->keyboardChannel || row.isCompact != other->isCompact)
            return false;
    }
    return true;
}

}  // namespace peer_daemon_detail

PeerDaemon::Impl::Connection::Connection(Impl& parent, Entry& peer, Dial dial, bool initiator, s::SessionTime now)
    : owner(parent),
      entry(peer),
      socket(std::move(dial.socket)),
      generation(++parent.nextConnection),
      outbound(initiator),
      connecting(dial.connecting),
      began(now.monotonic),
      mode(!initiator        ? s::SessionMode::Inbound
           : peer.peer.valid ? s::SessionMode::SavedReconnect
                             : s::SessionMode::FreshPairing) {
}

bool PeerDaemon::Impl::Connection::start(s::SessionTime now) {
    AsyncSessionWriter::Limits limits;
    limits.flushOnEnqueue = false;
    // Two connections retain the old daemon's aggregate transport budget.
    limits.maxQueuedBytes = std::size_t{64} * 1024 * 1024;
    writer = std::make_unique<AsyncSessionWriter>(socket.get(), limits);
    s::SessionConfig cfg{
        .mode = mode,
        .localHostName = owner.config.localHostName,
        .localChannel = static_cast<std::uint32_t>(owner.config.localChannel),
        .localKeyboardChannel = owner.keyboardChannel,
        .identity = owner.identity,
        .keyboardSerialIdentity = owner.keyboardSerial,
        .keyboardLinkTail = owner.keyboardTail,
        .bootstrapId = owner.bootstrapId,
        .bootstrapKey = owner.bootstrapKey,
        .peer = entry.peer,
        .initialOwnership = entry.flow.ownership,
        .remoteAddress = entry.peer.peerAddress,
        .localSettingsBody = owner.settingsBody,
        .coordinatedPeers = true,
        // Allow several ordinary heartbeat intervals without changing
        // the native direction or encoding of heartbeat traffic.
        .establishedIdleTimeout = 60s,
    };
    protocol = std::make_unique<s::FlowSession>(
        std::move(cfg), [&](const s::SessionAction& action) { return owner.effect(*this, action); });
    const auto result = protocol->begin(now);
    return result && result.value() == s::SessionProgress::Connected;
}

PeerDaemon::Impl::Impl(ServeConfig cfg, PersistedPeersState peers, Services effects, std::ostream& output,
                       std::ostream& errors)
    : config(std::move(cfg)),
      saved(std::move(peers)),
      services(std::move(effects)),
      out(output),
      err(errors),
      bootstrapId(w::hexToBytes(config.bootstrapKeyIdHex)),
      bootstrapKey(w::hexToBytes(config.bootstrapKeyHex)) {
    if (instance.empty() || saved.peers.size() > 2)
        throw std::invalid_argument("invalid peer registry/capacity");
    // Keep numeric generations distinct across daemon lifetimes, including
    // for a client request issued just before the daemon restarted.
    std::from_chars(instance.data(), instance.data() + 12, nextConnection, 16);
    std::error_code ec;
    legacyGuard = !config.removeGuardFile.empty() && std::filesystem::exists(config.removeGuardFile, ec);
    if (services.settings)
        settingsBody = services.settings();
    if (auto retained = decodeSettings(settingsBody)) {
        bool changed = false;
        for (auto& row : retained->rows) {
            for (const auto& old : saved.removedPeers) {
                if (row.channel == old.peerChannel && row.hostName == old.peerHostName && !row.hostName.empty()) {
                    row.hostName.clear();
                    changed = true;
                }
            }
        }
        if (changed) {
            if (const auto codec = w::ProtocolContext::create(identity))
                settingsBody = codec.value().settingsTableBody(*retained).valueOr(Bytes{});
        }
    }
    std::set<std::string> addresses, hosts;
    std::set<std::uint32_t> channels;
    for (auto& peer : saved.peers) {
        if (peer.peerId.empty())
            peer.peerId = legacyPeerId(peer);
        if (!validPeerId(peer.peerId) || entries.contains(peer.peerId) || !addresses.insert(peer.peerAddress).second ||
            (!peer.peerHostName.empty() && !hosts.insert(peer.peerHostName).second) ||
            !channels.insert(peer.peerChannel).second ||
            peer.peerChannel == static_cast<std::uint32_t>(config.localChannel))
            throw std::invalid_argument("ambiguous saved peers; refusing to replace records");
        auto entry = std::make_unique<Entry>();
        entry->peer = peer;
        entry->reconnect.reconnectEnabled = entry->reconnect.savedPeerPresenceEnabled =
            entry->reconnect.savedPeerReconnectEnabled = !config.noReconnect && !legacyGuard;
        entries.emplace(peer.peerId, std::move(entry));
    }
    if (!config.manualAdvertise && entries.empty() && !legacyGuard) {
        candidateAuthorized = true;
        pairingUntil = Clock::time_point::max();
        advertising.untilMs = AdvertisingState::kForever;
        advertising.pairAdvertise = true;
    }
}

PeerDaemon::Impl::Entry* PeerDaemon::Impl::selected() {
    if (const auto it = entries.find(saved.preferredPeerId); it != entries.end())
        return it->second.get();
    for (const auto& [id, entry] : entries)
        if (saved.preferredPeerChannel && entry->peer.peerChannel == *saved.preferredPeerChannel)
            return entry.get();
    return entries.empty() ? nullptr : entries.begin()->second.get();
}

bool PeerDaemon::Impl::blocked(const std::string& address, const std::string& host) const {
    return std::ranges::any_of(saved.removedPeers, [&](const auto& peer) {
        return peer.peerAddress == address || (!host.empty() && peer.peerHostName == host);
    });
}

PeerDaemon::Impl::Entry* PeerDaemon::Impl::byAddress(const std::string& address) {
    Entry* result = nullptr;
    for (const auto& [id, entry] : entries) {
        if (entry->peer.peerAddress == address && !entry->discard) {
            if (result)
                return nullptr;
            result = entry.get();
        }
    }
    return result;
}

bool PeerDaemon::Impl::commit(PersistedPeersState value) {
    if (!services.save || !services.save(value))
        return false;
    saved = std::move(value);
    return true;
}

bool PeerDaemon::Impl::persist(Connection& connection, PersistedPeerState peer) {
    if (connection.entry.discard || connection.entry.suppressed || connection.entry.connection.get() != &connection)
        return false;
    peer.peerId = connection.entry.peer.peerId;
    if (!peer.valid || peer.peerAddress != connection.entry.peer.peerAddress || peer.peerHostName.empty() ||
        peer.peerHostName == config.localHostName ||
        peer.peerHostName.find_first_of("\r\n\0", 0, 3) != std::string::npos ||
        peer.peerChannel == static_cast<std::uint32_t>(config.localChannel) ||
        (connection.entry.peer.confirmed && connection.entry.peer.valid &&
         (peer.peerChannel != connection.entry.peer.peerChannel ||
          (!connection.entry.peer.peerHostName.empty() && peer.peerHostName != connection.entry.peer.peerHostName)))) {
        connection.retired = true;
        return false;
    }
    if (std::ranges::any_of(saved.removedPeers, [&](const auto& removed) {
            if (removed.peerId == peer.peerId)
                return true;
            const bool sameEndpoint = removed.peerAddress == peer.peerAddress ||
                                      (!removed.peerHostName.empty() && removed.peerHostName == peer.peerHostName);
            return sameEndpoint && (!connection.entry.candidate || pairingAddress != peer.peerAddress);
        })) {
        connection.retired = true;
        return false;
    }
    auto value = saved;
    for (const auto& other : value.peers) {
        if (other.peerId != peer.peerId &&
            (other.peerAddress == peer.peerAddress || other.peerChannel == peer.peerChannel ||
             (!peer.peerHostName.empty() && other.peerHostName == peer.peerHostName))) {
            err << "peer identity/channel collision; existing authorization retained\n";
            connection.retired = true;
            return false;
        }
    }
    auto found = std::ranges::find(value.peers, peer.peerId, &PersistedPeerState::peerId);
    if (found == value.peers.end()) {
        if (value.peers.size() >= 2)
            return false;
        value.peers.push_back(peer);
    } else {
        *found = peer;
    }
    if (connection.entry.candidate && peer.confirmed && pairingAddress == peer.peerAddress) {
        std::erase_if(value.removedPeers, [&](const auto& old) {
            return old.peerAddress == peer.peerAddress || old.peerHostName == peer.peerHostName;
        });
    }
    if (value.preferredPeerId.empty() && !value.preferredPeerChannel) {
        value.preferredPeerId = peer.peerId;
        value.preferredPeerChannel = peer.peerChannel;
    }
    if (!commit(std::move(value)))
        return false;
    connection.entry.peer = std::move(peer);
    return true;
}

std::optional<w::DecodedSettings> PeerDaemon::Impl::decodeSettings(const Bytes& body) const {
    auto codec = w::ProtocolContext::create(identity);
    auto packet = w::parseFarsPacketResult(body);
    if (!codec || !packet || packet.value().klass != "SettingsPacket" || body.size() > 4096)
        return {};
    auto decoded = codec.value().settings(packet.value().payload);
    return decoded ? std::optional(decoded.value()) : std::nullopt;
}

bool PeerDaemon::Impl::acceptTopology(const Connection& connection, const w::DecodedSettings& incoming) {
    if ((removal && !removal->result) || !receivedRemovals.empty())
        return false;
    // A remote may still know a removed Linux peer through its own tunnel.
    // A third row is topology data, not authorization for that identity to
    // reconnect to Linux. Reject only if it identifies this connection as a
    // removed peer; otherwise rejecting the whole table strands survivors.
    const auto sourceChannel = connection.protocol->snapshot().peerChannel;
    for (const auto& row : incoming.rows) {
        if (row.channel != sourceChannel || row.hostName.empty())
            continue;
        if (std::ranges::any_of(saved.removedPeers, [&](const auto& old) {
                return row.hostName == old.peerHostName &&
                       (!connection.entry.candidate || pairingAddress != connection.entry.peer.peerAddress);
            }))
            return false;
    }
    return true;
}

void PeerDaemon::Impl::rememberSettings(Connection& connection, const Bytes& body) {
    // Removal history needs the native multi-host transaction, not the
    // session's legacy local-only normalization.
    if (!receivedRemovals.empty() || (removal && !removal->result) || connection.removal ||
        (entries.size() > 1 && connection.protocol && connection.protocol->snapshot().removed))
        return;
    const auto incoming = decodeSettings(body);
    if (!incoming)
        return;
    const auto previous = decodeSettings(settingsBody);
    if (previous && incoming->counter < previous->counter)
        return;
    if (previous && incoming->counter == previous->counter &&
        !peer_daemon_detail::sameDecodedSettings(*previous, *incoming)) {
        settingsConflict = true;
        return;
    }
    settingsConflict = false;
    settingsBody = body;
    if (services.saveSettings)
        static_cast<void>(services.saveSettings(body));
}

bool PeerDaemon::Impl::handlePeerFlowMove(Connection& connection, const s::PeerFlowMove& value) {
    auto& entry = connection.entry;
    if (!ready(entry) || !entry.peer.confirmed ||
        ((handoffPending || (handoffRequest != 0 && mouseLocal != true)) && handoffPeer != entry.peer.peerId))
        return false;
    entry.flow.seen = true;
    entry.flow.direction = value.direction;
    entry.flow.position = value.position;
    ++entry.flow.seq;
    handoffPeer = entry.peer.peerId;
    handoffConnection = connection.generation;
    handoffRequest = 0;
    handoffPending = false;
    return true;
}

void PeerDaemon::Impl::handleSwitchAcknowledged(Connection& connection, const s::SwitchAcknowledged& value) {
    auto& entry = connection.entry;
    entry.flow.ackSeen = true;
    entry.flow.ackTarget = value.target;
    ++entry.flow.ackSeq;
    connection.ackRequest = connection.request;
    if (handoffPeer == entry.peer.peerId && handoffConnection == connection.generation &&
        handoffRequest == connection.request)
        handoffPending = false;
}

void PeerDaemon::Impl::handleSwitchDevice(Connection& connection, const s::SwitchDevice& value) {
    auto& entry = connection.entry;
    if (handoffPending && handoffPeer != entry.peer.peerId)
        return;
    if (enabled && entry.peer.enabled && entry.peer.confirmed && connection.protocol &&
        connection.protocol->snapshot().peerChannelKnown && services.switchDevice) {
        services.switchDevice(entry.peer.peerId, connection.generation, entry.peer, connection.peerKeyboardChannel,
                              value, connection.hidPolicy);
    }
}

void PeerDaemon::Impl::handleSessionEvent(Connection& connection, const s::SessionEvent& value) {
    auto& entry = connection.entry;
    if (value.kind == s::SessionEvent::Kind::PeerUpdated || value.kind == s::SessionEvent::Kind::SettingsFinalized) {
        entry.reconnect.reconnectEnabled = !config.noReconnect;
        entry.reconnect.savedPeerPresenceEnabled = true;
        entry.reconnect.savedPeerReconnectEnabled =
            value.kind == s::SessionEvent::Kind::PeerUpdated && connection.mode == s::SessionMode::FreshPairing
                ? false
                : !config.noReconnect;
        if (entry.candidate && entry.peer.confirmed && value.kind == s::SessionEvent::Kind::SettingsFinalized) {
            entry.candidate = false;
            pairingResultId = entry.peer.peerId;
            candidateId.clear();
            candidateAuthorized = false;
            advertising.untilMs = 0;
            advertising.pairAdvertise = false;
            if (legacyGuard && removePeerStateFile(config.removeGuardFile))
                legacyGuard = false;
        }
    }
    if (value.kind == s::SessionEvent::Kind::OwnerHandshake && connection.mode == s::SessionMode::SavedReconnect &&
        entry.peer.confirmed)
        entry.reconnect.savedPeerReconnectEnabled = false;
}

bool PeerDaemon::Impl::effect(Connection& connection, const s::SessionAction& action) {
    auto& entry = connection.entry;
    return std::visit(
        [&](const auto& value) -> bool {
            using T = std::decay_t<decltype(value)>;
            if (connection.retired)
                return false;
            if constexpr (std::is_same_v<T, s::SendFrame>) {
                return connection.writer && connection.writer->queueFrame(value.bytes);
            } else if constexpr (std::is_same_v<T, s::PersistPeer>) {
                return persist(connection, value.peer);
            } else if constexpr (std::is_same_v<T, s::LocalSettingsUpdated>) {
                rememberSettings(connection, value.body);
            } else if constexpr (std::is_same_v<T, s::SettingsRemovalApplied>) {
                receivedRemovals.push_back(value);
            } else if constexpr (std::is_same_v<T, s::CheckSettingsTopology>) {
                return connection.protocol && acceptTopology(connection, value.settings);
            } else if constexpr (std::is_same_v<T, s::ForgetPeer>) {
                connection.removal = true;
                connection.draining = true;
                // Native removal is finalized outside the engine callback.
            } else if constexpr (std::is_same_v<T, s::Diagnostic>) {
                (value.error ? err : out) << "peer[" << entry.peer.peerId << "] " << value.message << '\n';
            } else if constexpr (std::is_same_v<T, s::KeyboardIdentityLearned>) {
                if (services.learnKeyboard)
                    services.learnKeyboard(value.identity);
            } else if constexpr (std::is_same_v<T, s::KeyboardMapping>) {
                connection.peerKeyboardChannel = value.channel;
            } else if constexpr (std::is_same_v<T, s::PeerFlowMove>) {
                return handlePeerFlowMove(connection, value);
            } else if constexpr (std::is_same_v<T, s::SwitchAcknowledged>) {
                handleSwitchAcknowledged(connection, value);
            } else if constexpr (std::is_same_v<T, s::CancelDeviceSwitches>) {
                if (services.cancelSwitches)
                    services.cancelSwitches(entry.peer.peerId, connection.generation);
            } else if constexpr (std::is_same_v<T, s::SwitchDevice>) {
                handleSwitchDevice(connection, value);
            } else if constexpr (std::is_same_v<T, s::ClipboardPacket>) {
                if (connection.protocol)
                    static_cast<void>(handleClipboardPacket(*connection.writer, connection.protocol->sessionKeyId(),
                                                            connection.protocol->sessionKey(), config.localHostName,
                                                            connection.clipboard, value.packet.klass,
                                                            value.packet.payload, out, err));
            } else if constexpr (std::is_same_v<T, s::SessionEvent>) {
                handleSessionEvent(connection, value);
            }
            return true;
        },
        action);
}

PeerDaemon::Impl::Entry* PeerDaemon::Impl::candidate(const std::string& address) {
    if (!candidateAuthorized || now.monotonic >= pairingUntil || entries.size() >= 2 ||
        (!pairingAddress.empty() && pairingAddress != address) || !candidateId.empty() || !validIpOrAny(address) ||
        isAnyAddress(address))
        return nullptr;
    auto entry = std::make_unique<Entry>();
    entry->peer.peerId = peer_daemon_detail::makeRandomHexId();
    if (!validPeerId(entry->peer.peerId))
        return nullptr;
    entry->peer.peerAddress = address;
    entry->peer.localHostName = config.localHostName;
    entry->peer.localChannel = static_cast<std::uint32_t>(config.localChannel);
    entry->peer.confirmed = false;
    entry->candidate = true;
    auto* result = entry.get();
    candidateId = entry->peer.peerId;
    pairingResultId = candidateId;
    entries.emplace(candidateId, std::move(entry));
    return result;
}

bool PeerDaemon::Impl::attach(Entry& entry, Dial dial, bool outbound) {
    if (!dial.socket || entry.discard || entry.suppressed)
        return false;
    if (entry.connection) {
        // A duplicate candidate must never take over a healthy connection.
        // Fresh/native completion retires its old transport before re-entry.
        return false;
    }
    entry.connection = std::make_unique<Connection>(*this, entry, std::move(dial), outbound, now);
    entry.lastConnection = entry.connection->generation;
    if (!entry.connection->connecting && !entry.connection->start(now)) {
        entry.connection.reset();
        return false;
    }
    return true;
}

bool PeerDaemon::Impl::ready(const Entry& entry) const {
    return !entry.suppressed && entry.connection && entry.connection->protocol && !entry.connection->draining &&
           entry.connection->protocol->snapshot().readiness.ready();
}

bool PeerDaemon::Impl::connected(const Entry& entry) const {
    return entry.connection && entry.connection->protocol && entry.connection->protocol->snapshot().active &&
           !entry.connection->draining;
}

void PeerDaemon::Impl::eraseCandidate(Entry& entry) {
    auto value = saved;
    std::erase_if(value.peers, [&](const auto& peer) { return peer.peerId == entry.peer.peerId; });
    if (value.peers.size() == saved.peers.size() || commit(std::move(value))) {
        entry.discard = true;
        if (candidateId == entry.peer.peerId)
            candidateId.clear();
    }
}

void PeerDaemon::Impl::retire(Entry& entry) {
    auto& c = *entry.connection;
    if (services.cancelSwitches)
        services.cancelSwitches(entry.peer.peerId, c.generation);
    if (c.protocol) {
        entry.lastFrames = c.protocol->snapshot().frames;
        frames += entry.lastFrames;
        entry.flow.ownership = c.protocol->ownership();
        c.protocol->close();
    }
    resetClipboardSession(c.clipboard);
    if (handoffPeer == entry.peer.peerId && handoffConnection == c.generation) {
        handoffPending = false;
        handoffPeer.clear();
        handoffConnection = handoffRequest = 0;
    }
    entry.reconnect.savedPeerReconnectEnabled = entry.reconnect.reconnectEnabled =
        !config.noReconnect && !entry.discard && !entry.suppressed;
    entry.nextConnect = now.monotonic + 5s;
    if (c.mode == s::SessionMode::FreshPairing && entry.peer.confirmed)
        entry.nextConnect = now.monotonic;
    if (entry.candidate) {
        if (entry.peer.confirmed) {
            entry.candidate = false;
            candidateId.clear();
            candidateAuthorized = false;
            advertising.untilMs = 0;
            advertising.pairAdvertise = false;
            entry.nextConnect = now.monotonic;
        } else if (c.mode == s::SessionMode::FreshPairing && candidateAuthorized && !config.noReconnect &&
                   entry.peer.valid && entry.peer.settingsCounter == 0 && !entry.peer.peerHostName.empty() &&
                   now.monotonic - c.began >= 60s && !entry.continuation) {
            entry.continuation = true;
            entry.nextConnect = now.monotonic;
        } else if (candidateAuthorized && now.monotonic < pairingUntil && !entry.peer.valid && !entry.suppressed &&
                   !entry.discard && (!c.protocol || !c.protocol->snapshot().peerChannelKnown)) {
            // A transport can disappear before DeviceConnect (for example
            // while Options+ is still opening the pairing window). Keep
            // only this candidate authorized until its original deadline,
            // and allow an inbound connection during the dial backoff.
        } else {
            eraseCandidate(entry);
            candidateAuthorized = false;
            advertising.untilMs = 0;
            advertising.pairAdvertise = false;
        }
    }
    entry.connection.reset();
}

PeerDaemon::PeerDaemon(ServeConfig config, PersistedPeersState saved, Services services, std::ostream& out,
                       std::ostream& err)
    : _impl(std::make_unique<Impl>(std::move(config), std::move(saved), std::move(services), out, err)) {
}
PeerDaemon::~PeerDaemon() = default;

bool PeerDaemon::accept(UniqueFd socket, const std::string& address, s::SessionTime now) {
    _impl->now = now;
    auto* entry = _impl->byAddress(address);
    if (_impl->blocked(address) && (!entry || !entry->candidate || _impl->pairingAddress != address))
        return false;
    if (_impl->legacyGuard && (!entry || !entry->candidate))
        return false;
    if (!entry) {
        if (_impl->blocked(address) || _impl->legacyGuard)
            return false;
        if (!_impl->candidateAuthorized && _impl->enabled && _impl->entries.size() < 2 &&
            (!_impl->removal || _impl->removal->result) && address == _impl->discoveryPairingAddress &&
            now.monotonic < _impl->discoveryPairingUntil) {
            _impl->pairingAddress = address;
            _impl->pairingUntil = _impl->discoveryPairingUntil;
            _impl->candidateAuthorized = true;
            _impl->discoveryPairingUntil = {};
        }
        entry = _impl->candidate(address);
    }
    return entry && _impl->attach(*entry, {std::move(socket), false}, false);
}

void PeerDaemon::advance(s::SessionTime now) {
    auto& i = *_impl;
    i.now = now;
    i.finishRemoval();
    if (i.handoffPending && now.monotonic >= i.handoffDeadline) {
        i.handoffPending = false;
        const auto peer = i.entries.find(i.handoffPeer);
        if (peer != i.entries.end() && peer->second->connection &&
            peer->second->connection->generation == i.handoffConnection && peer->second->connection->protocol)
            peer->second->connection->protocol->setEnabled(false);  // Cancels this request before late ACKs.
        // Keep the target identity as clipboard provenance, never claim an ACK.
        i.err << "host switch acknowledgement timed out; destination unchanged\n";
    }
    for (auto& [id, entryPtr] : i.entries) {
        auto& entry = *entryPtr;
        if (entry.candidate && !entry.connection &&
            (!i.candidateAuthorized || (now.monotonic >= i.pairingUntil && !entry.continuation))) {
            i.eraseCandidate(entry);
            continue;
        }
        if (!entry.connection && !entry.discard && now.monotonic >= entry.nextConnect && i.services.connect &&
            !entry.suppressed && (entry.candidate || (entry.reconnect.savedPeerReconnectEnabled && !i.legacyGuard))) {
            if (i.services.presence)
                i.services.presence(entry.peer.peerAddress);
            entry.nextConnect = now.monotonic + 5s;
            static_cast<void>(i.attach(entry, i.services.connect(entry.peer.peerAddress), true));
        }
        if (!entry.connection)
            continue;
        auto& c = *entry.connection;
        if (c.connecting) {
            pollfd event{c.socket.get(), POLLOUT, 0};
            const auto polled = poll(&event, 1, 0);
            if (polled > 0) {
                int error = 0;
                socklen_t size = sizeof(error);
                if (getsockopt(c.socket.get(), SOL_SOCKET, SO_ERROR, &error, &size) != 0 || error != 0 ||
                    (event.revents & POLLNVAL) || !c.start(now))
                    c.retired = true;
                c.connecting = false;
            } else if (now.monotonic - c.began >= 3s) {
                c.retired = true;
            }
        }
        if (c.protocol && !c.retired) {
            auto& protocol = *c.protocol;
            if (!c.draining) {
                protocol.updateHostState(entry.peer, i.keyboardChannel, i.keyboardTail, i.identity.keyboard,
                                         i.keyboardSerial);
                protocol.setEnabled(i.enabled && entry.peer.enabled);
                protocol.observeMouse(i.mouseLocal == true ? std::optional<int>(i.config.localChannel) : std::nullopt);
                bool busy = false;
                std::array<char, 8192> bytes;
                // A bounded input turn keeps B's timers/control responsive when
                // A streams clipboard or sends a burst of small frames.
                for (unsigned budget = 0; budget < 4; ++budget) {
                    const auto count = recv(c.socket.get(), bytes.data(), bytes.size(), MSG_DONTWAIT);
                    if (count < 0 && errno == EINTR)
                        continue;
                    if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                        break;
                    if (count <= 0) {
                        c.draining = true;
                        break;
                    }
                    busy = true;
                    const auto result = protocol.processInput({bytes.data(), static_cast<std::size_t>(count)}, now);
                    i.stageReceivedRemovals();
                    if (!result || result.value() == s::SessionProgress::Closed) {
                        c.draining = true;
                        break;
                    }
                    if (c.draining || c.retired)
                        break;
                }
                if (!c.draining && !c.retired) {
                    const auto result =
                        protocol.advance(now, busy ? s::TickMode::TransportBusy : s::TickMode::TransportIdle);
                    if (!result || result.value() == s::SessionProgress::Closed)
                        c.draining = true;
                }
                if (protocol.ownership().revision() != c.ownerRevision) {
                    c.ownerRevision = protocol.ownership().revision();
                    entry.flow.ownership = protocol.ownership();
                    if (i.services.ownerChanged)
                        i.services.ownerChanged(protocol.ownership());
                }
                // Receiving Settings is not confirmation. A rejected or
                // incomplete table must not hold a selective pairing open.
                const bool pairingTimedOut =
                    entry.candidate && !entry.peer.confirmed &&
                    now.monotonic - c.began >= std::chrono::milliseconds(kFreshPairingSettingsWaitMs);
                if (pairingTimedOut)
                    i.err << "peer[" << entry.peer.peerId << "] pairing timed out waiting for confirmed Settings\n";
                if ((c.outbound && protocol.snapshot().phaseComplete) || pairingTimedOut)
                    c.draining = true;
            }
            if ((!c.draining && !serviceClipboardSession(*c.writer, protocol.sessionKeyId(), protocol.sessionKey(),
                                                         i.config.localHostName, c.clipboard, i.err)) ||
                !c.writer->flush())
                c.retired = true;
            if (c.draining && !c.writer->pending() && (!c.closeAfter || now.monotonic >= *c.closeAfter))
                c.retired = true;
            if (c.draining && c.closeAfter && now.monotonic >= *c.closeAfter + 2s)
                c.retired = true;  // Bounded FIFO draining, never proof of receipt.
        }
        if (c.retired)
            i.retire(entry);
    }
    std::erase_if(i.entries, [](const auto& pair) { return pair.second->discard && !pair.second->connection; });
    if (i.candidateAuthorized && now.monotonic < i.pairingUntil && now.monotonic >= i.nextPresence) {
        if (i.services.presence)
            i.services.presence(i.pairingAddress.empty() ? i.config.broadcastAddress : i.pairingAddress);
        i.nextPresence = now.monotonic + 1s;
    }
}

ControlReply PeerDaemon::control(const Args& tokens) {
    return _impl->control(tokens);
}

bool PeerDaemon::discovered(const std::string& address, const std::optional<std::uint32_t>& channel,
                            const std::string& hostName, bool initiate, bool discoveryRequest) {
    auto& i = *_impl;
    auto* entry = i.byAddress(address);
    // Answer an explicit search when Flow is on and there is room for a peer.
    // Visibility does not open a pairing window or lift a removal guard.
    const bool availableForDiscovery = discoveryRequest && i.enabled && !i.legacyGuard &&
                                       (!i.removal || i.removal->result) && !i.candidateAuthorized &&
                                       i.entries.size() < 2 &&
                                       (i.config.peerAddress.empty() || i.config.peerAddress == address);
    if (i.blocked(address, hostName) && (!entry || !entry->candidate || i.pairingAddress != address))
        return availableForDiscovery;
    if (!entry && !hostName.empty()) {
        for (const auto& [id, candidate] : i.entries) {
            if (candidate->peer.peerHostName == hostName &&
                (!channel || *channel == candidate->peer.peerChannel || *channel == candidate->peer.peerChannel + 1)) {
                if (entry)
                    return false;
                entry = candidate.get();
            }
        }
    }
    if (entry) {
        if (entry->peer.peerAddress != address) {
            if (entry->connection)
                return entry->reconnect.savedPeerPresenceEnabled;  // Do not migrate active transports.
            auto updated = entry->peer;
            updated.peerAddress = address;
            auto value = i.saved;
            if (const auto found = std::ranges::find(value.peers, entry->peer.peerId, &PersistedPeerState::peerId);
                found != value.peers.end()) {
                *found = updated;
                if (i.commit(std::move(value)))
                    entry->peer = std::move(updated);
            }
        }
        if (entry->reconnect.savedPeerReconnectEnabled && !entry->connection && initiate)
            entry->nextConnect = std::min(entry->nextConnect, i.now.monotonic);
        return !i.legacyGuard &&
               (entry->candidate || entry->reconnect.savedPeerPresenceEnabled || entry->reconnect.reconnectEnabled);
    }
    if (!i.config.peerAddress.empty() && i.config.peerAddress != address)
        return false;
    if (availableForDiscovery) {
        // Answer searches without dialing. The requester starts pairing by
        // opening TCP from the same address during this short window.
        i.discoveryPairingAddress = address;
        i.discoveryPairingUntil = i.now.monotonic + 30s;
    }
    if (initiate)
        return i.candidate(address) != nullptr || availableForDiscovery;
    return i.candidateAuthorized && i.now.monotonic < i.pairingUntil;
}

void PeerDaemon::updateKeyboard(std::uint32_t channel, Bytes identity, Bytes serial, Bytes tail) {
    _impl->keyboardChannel = channel;
    _impl->identity.keyboard = std::move(identity);
    _impl->keyboardSerial = std::move(serial);
    _impl->keyboardTail = std::move(tail);
}

void PeerDaemon::observeMouse(std::optional<bool> local) {
    _impl->mouseLocal = local;
}

std::vector<int> PeerDaemon::descriptors() const {
    std::vector<int> result;
    for (const auto& [id, entry] : _impl->entries)
        if (entry->connection)
            result.push_back(entry->connection->socket.get());
    return result;
}

std::vector<pollfd> PeerDaemon::pollDescriptors() const {
    std::vector<pollfd> result;
    for (const auto& [id, entry] : _impl->entries) {
        if (!entry->connection)
            continue;
        const auto& c = *entry->connection;
        short events = POLLIN;
        if (c.connecting || (c.writer && c.writer->pending()))
            events |= POLLOUT;
        result.push_back({c.socket.get(), events, 0});
    }
    return result;
}

int PeerDaemon::waitMs(s::SessionTime now, int maximum) const {
    int wait = std::clamp(maximum, 0, 50);
    for (const auto& [id, entry] : _impl->entries) {
        if (!entry->connection)
            continue;
        const auto& c = *entry->connection;
        if (!c.protocol) {
            if (c.connecting)
                wait = std::min(wait, 25);
            continue;
        }
        if (c.writer->pending())
            wait = std::min(wait, 5);
        if (const auto deadline = c.protocol->nextDeadline()) {
            const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(*deadline - now.monotonic).count();
            wait = static_cast<int>(std::clamp<std::int64_t>(remaining, 0, wait));
        }
    }
    return wait;
}

bool PeerDaemon::hasConnections() const {
    return std::ranges::any_of(_impl->entries, [](const auto& item) { return bool(item.second->connection); });
}

std::uint64_t PeerDaemon::totalFrames() const {
    auto count = _impl->frames;
    for (const auto& [id, entry] : _impl->entries)
        if (entry->connection && entry->connection->protocol)
            count += entry->connection->protocol->snapshot().frames;
    return count;
}

const PersistedPeersState& PeerDaemon::peers() const {
    return _impl->saved;
}

}  // namespace logi::flow::cli
