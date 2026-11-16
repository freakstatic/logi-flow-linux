#include "logi/flow/cli/PeerDaemon.hpp"

#include "logi/flow/cli/AdvertiseCommand.hpp"
#include "logi/flow/cli/CliClipboard.hpp"
#include "logi/flow/cli/ClipboardSession.hpp"
#include "logi/flow/cli/ControlDispatcher.hpp"
#include "logi/flow/cli/ControlSwitchRequest.hpp"
#include "logi/flow/cli/PairingCompletionPolicy.hpp"
#include "logi/flow/cli/SessionSettings.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <map>
#include <poll.h>
#include <set>
#include <sstream>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace logi::flow::cli {
namespace {
namespace s = session;
namespace w = lib;
using namespace std::chrono_literals;

std::optional<std::uint64_t> unsignedValue(const std::string& text) {
    std::uint64_t value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    if (text.empty() || result.ec != std::errc{} || result.ptr != text.data() + text.size())
        return {};
    return value;
}

std::string newId() {
    std::string error;
    return w::bytesToHex(w::randomBytes(16, &error));
}

bool sameSettings(const w::DecodedSettings& a, const w::DecodedSettings& b) {
    if (a.preferences.layout != b.preferences.layout || a.preferences.on != b.preferences.on ||
        a.preferences.ctrlKey != b.preferences.ctrlKey || a.preferences.copyPaste != b.preferences.copyPaste ||
        a.preferences.dragDrop != b.preferences.dragDrop || a.preferences.hotCorners != b.preferences.hotCorners ||
        a.preferences.keyboardLink != b.preferences.keyboardLink || a.keyboardIdentity != b.keyboardIdentity ||
        a.rows.size() != b.rows.size())
        return false;
    for (const auto& row : a.rows) {
        const auto other = std::ranges::find_if(b.rows, [&](const auto& candidate) {
            return candidate.channel == row.channel;
        });
        if (other == b.rows.end() || row.hostName != other->hostName || row.enabled != other->enabled ||
            row.keyboardChannel != other->keyboardChannel || row.isCompact != other->isCompact)
            return false;
    }
    return true;
}
}  // namespace

struct PeerDaemon::Impl {
    struct Connection;
    struct Entry {
        PersistedPeerState peer;
        PeerFlowState flow;
        PeerConnectionState reconnect;
        std::unique_ptr<Connection> connection;
        Clock::time_point nextConnect{};
        std::uint64_t lastConnection = 0;
        std::uint64_t lastFrames = 0;
        bool candidate = false;
        bool continuation = false;
        bool discard = false;
        bool suppressed = false;
    };
    struct Connection {
        Impl& owner;
        Entry& entry;
        UniqueFd socket;
        std::uint64_t generation;
        bool outbound;
        bool connecting;
        bool draining = false;
        bool removal = false;
        bool retired = false;
        std::optional<Clock::time_point> closeAfter;
        Clock::time_point began;
        s::SessionMode mode;
        std::unique_ptr<AsyncSessionWriter> writer;
        std::unique_ptr<s::FlowSession> protocol;
        ClipboardSyncState clipboard;
        HidSwitchPolicy hidPolicy;
        std::uint64_t request = 0;
        std::uint64_t ackRequest = 0;
        std::uint64_t ownerRevision = 0;
        std::uint32_t peerKeyboardChannel = w::unsetSettingsKeyboardChannel();

        Connection(Impl& parent, Entry& peer, Dial dial, bool initiator, s::SessionTime now)
            : owner(parent), entry(peer), socket(std::move(dial.socket)),
              generation(++parent.nextConnection), outbound(initiator), connecting(dial.connecting),
              began(now.monotonic),
              mode(!initiator ? s::SessionMode::Inbound :
                   peer.peer.valid ? s::SessionMode::SavedReconnect : s::SessionMode::FreshPairing) {}

        bool start(s::SessionTime now) {
            AsyncSessionWriter::Limits limits;
            limits.flushOnEnqueue = false;
            // Two connections retain the old daemon's aggregate transport budget.
            limits.maxQueuedBytes = std::size_t{64} * 1024 * 1024;
            writer = std::make_unique<AsyncSessionWriter>(socket.get(), limits);
            s::SessionConfig config{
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
            protocol = std::make_unique<s::FlowSession>(std::move(config), [&](const s::SessionAction& action) {
                return owner.effect(*this, action);
            });
            const auto result = protocol->begin(now);
            return result && result.value() == s::SessionProgress::Connected;
        }
    };

    ServeConfig config;
    PersistedPeersState saved;
    Services services;
    std::ostream& out;
    std::ostream& err;
    std::map<std::string, std::unique_ptr<Entry>> entries;
    w::ProtocolIdentity identity = w::legacyIdentitySnapshot();
    Bytes bootstrapId, bootstrapKey, settingsBody;
    std::uint32_t keyboardChannel = w::unsetSettingsKeyboardChannel();
    Bytes keyboardSerial, keyboardTail;
    std::optional<bool> mouseLocal;
    bool enabled = true;
    bool settingsConflict = false;
    bool legacyGuard = false;
    std::uint64_t nextConnection = 0;
    std::uint64_t frames = 0;
    std::string instance = newId();
    std::string handoffPeer;
    std::uint64_t handoffConnection = 0;
    std::uint64_t handoffRequest = 0;
    bool handoffPending = false;
    Clock::time_point handoffDeadline{};
    struct Removal {
        std::string peerId;
        std::vector<std::string> peerIds;
        Bytes localBody;
        Clock::time_point deadline;
        unsigned recipients = 0;
        std::optional<Bytes> result;
    };
    std::shared_ptr<Removal> removal;
    std::vector<s::SettingsRemovalApplied> receivedRemovals;
    std::string candidateId;
    std::string pairingResultId;
    std::string pairingAddress;
    bool candidateAuthorized = false;
    Clock::time_point pairingUntil{};
    s::SessionTime now = s::SessionTime::now();
    Clock::time_point started = now.monotonic;
    Clock::time_point nextPresence{};
    AdvertisingState advertising;
    std::string error;
    UdpSender unusedUdp;
    Entry empty;

    Impl(ServeConfig cfg, PersistedPeersState peers, Services effects, std::ostream& output, std::ostream& errors)
        : config(std::move(cfg)), saved(std::move(peers)), services(std::move(effects)), out(output), err(errors),
          bootstrapId(w::hexToBytes(config.bootstrapKeyIdHex)), bootstrapKey(w::hexToBytes(config.bootstrapKeyHex)),
          unusedUdp{config.localChannel, bootstrapId, bootstrapKey, error, config.localHostName,
                    config.broadcastAddress} {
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
            for (auto& row : retained->rows)
                for (const auto& old : saved.removedPeers)
                    if (row.channel == old.peerChannel && row.hostName == old.peerHostName &&
                        !row.hostName.empty()) {
                        row.hostName.clear();
                        changed = true;
                    }
            if (changed) {
                const auto codec = w::ProtocolContext::create(identity);
                if (codec)
                    settingsBody = codec.value().settingsTableBody(*retained).valueOr(Bytes{});
            }
        }
        std::set<std::string> addresses, hosts;
        std::set<std::uint32_t> channels;
        for (auto& peer : saved.peers) {
            if (peer.peerId.empty())
                peer.peerId = legacyPeerId(peer);
            if (!validPeerId(peer.peerId) || entries.contains(peer.peerId) ||
                !addresses.insert(peer.peerAddress).second ||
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

    Entry* selected() {
        if (const auto it = entries.find(saved.preferredPeerId); it != entries.end())
            return it->second.get();
        for (const auto& [id, entry] : entries)
            if (saved.preferredPeerChannel && entry->peer.peerChannel == *saved.preferredPeerChannel)
                return entry.get();
        return entries.empty() ? nullptr : entries.begin()->second.get();
    }
    bool blocked(const std::string& address, const std::string& host = {}) const {
        return std::ranges::any_of(saved.removedPeers, [&](const auto& peer) {
            return peer.peerAddress == address || (!host.empty() && peer.peerHostName == host);
        });
    }
    Entry* byAddress(const std::string& address) {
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
    bool commit(PersistedPeersState value) {
        if (!services.save || !services.save(value))
            return false;
        saved = std::move(value);
        return true;
    }
    bool persist(Connection& connection, PersistedPeerState peer) {
        if (connection.entry.discard || connection.entry.suppressed ||
            connection.entry.connection.get() != &connection)
            return false;
        peer.peerId = connection.entry.peer.peerId;
        if (!peer.valid || peer.peerAddress != connection.entry.peer.peerAddress ||
            peer.peerHostName.empty() || peer.peerHostName == config.localHostName ||
            peer.peerHostName.find_first_of("\r\n\0", 0, 3) != std::string::npos ||
            peer.peerChannel == static_cast<std::uint32_t>(config.localChannel) ||
            (connection.entry.peer.confirmed && connection.entry.peer.valid &&
             (peer.peerChannel != connection.entry.peer.peerChannel ||
              (!connection.entry.peer.peerHostName.empty() &&
               peer.peerHostName != connection.entry.peer.peerHostName)))) {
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
            if (other.peerId != peer.peerId && (other.peerAddress == peer.peerAddress ||
                other.peerChannel == peer.peerChannel || (!peer.peerHostName.empty() &&
                                                          other.peerHostName == peer.peerHostName))) {
                err << "peer identity/channel collision; existing authorization retained\n";
                connection.retired = true;
                return false;
            }
        }
        auto found = std::ranges::find_if(value.peers, [&](const auto& old) { return old.peerId == peer.peerId; });
        if (found == value.peers.end()) {
            if (value.peers.size() >= 2)
                return false;
            value.peers.push_back(peer);
        } else {
            *found = peer;
        }
        if (connection.entry.candidate && peer.confirmed && pairingAddress == peer.peerAddress)
            std::erase_if(value.removedPeers, [&](const auto& old) {
                return old.peerAddress == peer.peerAddress || old.peerHostName == peer.peerHostName;
            });
        if (value.preferredPeerId.empty() && !value.preferredPeerChannel) {
            value.preferredPeerId = peer.peerId;
            value.preferredPeerChannel = peer.peerChannel;
        }
        if (!commit(std::move(value)))
            return false;
        connection.entry.peer = std::move(peer);
        return true;
    }

    std::optional<w::DecodedSettings> decodeSettings(const Bytes& body) const {
        auto codec = w::ProtocolContext::create(identity);
        auto packet = w::parseFarsPacketResult(body);
        if (!codec || !packet || packet.value().klass != "SettingsPacket" || body.size() > 4096)
            return {};
        auto decoded = codec.value().settings(packet.value().payload);
        return decoded ? std::optional(decoded.value()) : std::nullopt;
    }
    bool acceptTopology(const Connection& connection, const w::DecodedSettings& incoming) {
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
    void rememberSettings(Connection& connection, const Bytes& body) {
        // Removal history needs the native multi-host transaction, not the
        // session's legacy local-only normalization.
        if (!receivedRemovals.empty() || (removal && !removal->result) || connection.removal ||
            (entries.size() > 1 && connection.protocol &&
                                   connection.protocol->snapshot().removed))
            return;
        const auto incoming = decodeSettings(body);
        if (!incoming)
            return;
        const auto previous = decodeSettings(settingsBody);
        if (previous && incoming->counter < previous->counter)
            return;
        if (previous && incoming->counter == previous->counter && !sameSettings(*previous, *incoming)) {
            settingsConflict = true;
            return;
        }
        settingsConflict = false;
        settingsBody = body;
        if (services.saveSettings)
            static_cast<void>(services.saveSettings(body));
    }

    bool effect(Connection& connection, const s::SessionAction& action) {
        auto& entry = connection.entry;
        return std::visit([&](const auto& value) -> bool {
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
                if (!ready(entry) || !entry.peer.confirmed ||
                    ((handoffPending || (handoffRequest != 0 && mouseLocal != true)) &&
                     handoffPeer != entry.peer.peerId))
                    return false;
                entry.flow.seen = true;
                entry.flow.direction = value.direction;
                entry.flow.position = value.position;
                ++entry.flow.seq;
                handoffPeer = entry.peer.peerId;
                handoffConnection = connection.generation;
                handoffRequest = 0;
                handoffPending = false;
            } else if constexpr (std::is_same_v<T, s::SwitchAcknowledged>) {
                entry.flow.ackSeen = true;
                entry.flow.ackTarget = value.target;
                ++entry.flow.ackSeq;
                connection.ackRequest = connection.request;
                if (handoffPeer == entry.peer.peerId && handoffConnection == connection.generation &&
                    handoffRequest == connection.request)
                    handoffPending = false;
            } else if constexpr (std::is_same_v<T, s::CancelDeviceSwitches>) {
                if (services.cancelSwitches)
                    services.cancelSwitches(entry.peer.peerId, connection.generation);
            } else if constexpr (std::is_same_v<T, s::SwitchDevice>) {
                if (handoffPending && handoffPeer != entry.peer.peerId)
                    return true;
                if (enabled && entry.peer.enabled && entry.peer.confirmed && connection.protocol &&
                    connection.protocol->snapshot().peerChannelKnown && services.switchDevice) {
                    services.switchDevice(entry.peer.peerId, connection.generation, entry.peer,
                        connection.peerKeyboardChannel, value, connection.hidPolicy);
                }
            } else if constexpr (std::is_same_v<T, s::ClipboardPacket>) {
                if (connection.protocol)
                    static_cast<void>(handleClipboardPacket(*connection.writer, connection.protocol->sessionKeyId(),
                        connection.protocol->sessionKey(), config.localHostName, connection.clipboard,
                        value.packet.klass, value.packet.payload, out, err));
            } else if constexpr (std::is_same_v<T, s::SessionEvent>) {
                if (value.kind == s::SessionEvent::Kind::PeerUpdated ||
                    value.kind == s::SessionEvent::Kind::SettingsFinalized) {
                    entry.reconnect.reconnectEnabled = !config.noReconnect;
                    entry.reconnect.savedPeerPresenceEnabled = true;
                    entry.reconnect.savedPeerReconnectEnabled =
                        value.kind == s::SessionEvent::Kind::PeerUpdated &&
                        connection.mode == s::SessionMode::FreshPairing ? false : !config.noReconnect;
                    if (entry.candidate && entry.peer.confirmed &&
                        value.kind == s::SessionEvent::Kind::SettingsFinalized) {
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
                if (value.kind == s::SessionEvent::Kind::OwnerHandshake &&
                    connection.mode == s::SessionMode::SavedReconnect && entry.peer.confirmed)
                    entry.reconnect.savedPeerReconnectEnabled = false;
            }
            return true;
        }, action);
    }

    Entry* candidate(const std::string& address) {
        if (!candidateAuthorized || now.monotonic >= pairingUntil || entries.size() >= 2 ||
            (!pairingAddress.empty() && pairingAddress != address) ||
            !candidateId.empty() || !validIpOrAny(address) || isAnyAddress(address))
            return nullptr;
        auto entry = std::make_unique<Entry>();
        entry->peer.peerId = newId();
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
    bool attach(Entry& entry, Dial dial, bool outbound) {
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
    bool ready(const Entry& entry) const {
        return !entry.suppressed && entry.connection && entry.connection->protocol && !entry.connection->draining &&
               entry.connection->protocol->snapshot().readiness.ready();
    }
    bool connected(const Entry& entry) const {
        return entry.connection && entry.connection->protocol &&
               entry.connection->protocol->snapshot().active && !entry.connection->draining;
    }
    void eraseCandidate(Entry& entry) {
        auto value = saved;
        std::erase_if(value.peers, [&](const auto& peer) { return peer.peerId == entry.peer.peerId; });
        if (value.peers.size() == saved.peers.size() || commit(std::move(value))) {
            entry.discard = true;
            if (candidateId == entry.peer.peerId)
                candidateId.clear();
        }
    }
    void retire(Entry& entry) {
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
                       entry.peer.valid && entry.peer.settingsCounter == 0 &&
                       !entry.peer.peerHostName.empty() && now.monotonic - c.began >= 60s && !entry.continuation) {
                entry.continuation = true;
                entry.nextConnect = now.monotonic;
            } else if (candidateAuthorized && now.monotonic < pairingUntil && !entry.peer.valid &&
                       !entry.suppressed && !entry.discard &&
                       (!c.protocol || !c.protocol->snapshot().peerChannelKnown)) {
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

    Bytes legacyStatus(Entry& entry) {
        auto& connection = entry.connection;
        ClipboardSyncState emptyClipboard;
        auto& clipboard = connection ? connection->clipboard : emptyClipboard;
        auto peer = entry.peer;
        std::replace_if(peer.peerHostName.begin(), peer.peerHostName.end(), [](unsigned char ch) {
            return ch <= ' ' || ch == 127;
        }, '_');
        auto dispatcher = legacyDispatcher(entry, clipboard, &peer);
        const auto response = dispatcher.handleServerControl({"status"}, connected(entry), ready(entry),
            peer.peerHostName, peer.valid, peer.peerChannel,
            static_cast<int>(connection && connection->protocol ? connection->protocol->snapshot().frames :
                                                                  entry.lastFrames),
            connection && connection->protocol ? connection->protocol->sessionKeyId() : Bytes{}, {}, {});
        return std::get<Bytes>(response);
    }
    ControlDispatcher legacyDispatcher(Entry& entry, ClipboardSyncState& clipboard,
                                        PersistedPeerState* statusPeer = nullptr) {
        return {
            .peerState = statusPeer ? *statusPeer : entry.peer,
            .adState = advertising, .peerFlow = entry.flow, .clipboardState = clipboard,
            .udp = unusedUdp, .daemonStart = started, .localChannel = config.localChannel,
            .removeGuardFile = config.removeGuardFile, .stateFile = config.stateFile,
            .lastPeerFile = config.lastPeerFile, .peerAddress = config.peerAddress,
            .broadcastAddress = config.broadcastAddress, .flowServiceEnabled = enabled,
            .connection = entry.reconnect, .manualAdvertise = config.manualAdvertise,
            .noReconnect = config.noReconnect, .out = out, .scanFromDaemon = {}, .reloadDeviceSettings = {},
            .handleDeviceSettings = {},
        };
    }
    Bytes status() {
        Entry* primary = selected();
        auto text = legacyStatus(primary ? *primary : empty);
        while (!text.empty() && (text.back() == '\n' || text.back() == '\r'))
            text.pop_back();
        std::ostringstream result;
        result << text << " protocolVersion=2 capabilities=multi-peer daemonInstance=" << instance
               << " selectedPeerId=" << (primary ? primary->peer.peerId : "")
               << " handoffPeerId=" << handoffPeer << " handoffConnection=" << handoffConnection
               << " handoffRequestId=" << handoffRequest << " settingsConflict=" << (settingsConflict ? 1 : 0)
               << " pairingPeerId=" << pairingResultId
               << " handoffPending=" << (handoffPending ? 1 : 0)
               << " removalPending=" << (removal && !removal->result ? 1 : 0)
               << " flowMouseLocal=" << (mouseLocal ? (*mouseLocal ? "1" : "0") : "unknown")
               << " peerCount=" << entries.size();
        unsigned index = 0;
        for (const auto& [id, entry] : entries) {
            const std::string prefix = "peer" + std::to_string(index++) + ".";
            auto host = entry->peer.peerHostName;
            std::replace_if(host.begin(), host.end(), [](unsigned char ch) { return ch <= ' ' || ch == 127; }, '_');
            result << " " << prefix << "id=" << id << " " << prefix << "host=" << host
                   << " " << prefix << "hostHex=" << w::bytesToHex(entry->peer.peerHostName)
                   << " " << prefix << "address=" << entry->peer.peerAddress
                   << " " << prefix << "channel=" << (entry->peer.valid ? std::to_string(entry->peer.peerChannel) : "unknown")
                   << " " << prefix << "paired=" << (entry->peer.valid && entry->peer.confirmed ? 1 : 0)
                   << " " << prefix << "connected=" << (connected(*entry) ? 1 : 0)
                   << " " << prefix << "ready=" << (ready(*entry) ? 1 : 0)
                   << " " << prefix << "enabled=" << (entry->peer.enabled ? "true" : "false")
                   << " " << prefix << "connection=" << entry->lastConnection;
            if (entry->suppressed)
                result << " " << prefix << "lastError=removal-persistence-failed";
            auto fields = splitWhitespace(legacyStatus(*entry));
            for (const auto& field : fields) {
                if (field.starts_with("session") || field.starts_with("clipboard") || field.starts_with("peerFlow."))
                    result << " " << prefix << field;
            }
            result << " " << prefix << "ackRequestId=" <<
                (entry->connection ? entry->connection->ackRequest : 0);
        }
        return result.str() + "\n";
    }

    Entry* target(const Args& tokens, bool requireConnection, std::string* message) {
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
            const auto found = entries.find(id);
            if (found != entries.end())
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
            const auto generation = unsignedValue(generationText);
            if (!generation || !entry->connection || entry->connection->generation != *generation) {
                *message = "error stale peer connection\n";
                return nullptr;
            }
        } else if (entries.size() > 1 && requireConnection) {
            *message = "error connection generation required\n";
            return nullptr;
        }
        if (requireConnection && (!entry->connection || !entry->connection->protocol ||
                                  !connected(*entry))) {
            *message = "error peer has no active Flow session\n";
            return nullptr;
        }
        return entry;
    }

    ControlReply advertise(const Args& tokens) {
        Bytes parseError;
        const auto request = parseAdvertiseRequest(tokens, &parseError);
        if (!request)
            return parseError;
        if (removal && !removal->result)
            return Bytes("error a topology removal is in progress\n");
        if (request->mode == AdvertiseMode::Stop) {
            candidateAuthorized = false;
            pairingUntil = {};
            advertising.untilMs = 0;
            advertising.pairAdvertise = false;
            if (!candidateId.empty()) {
                auto it = entries.find(candidateId);
                if (it != entries.end()) {
                    if (it->second->connection)
                        it->second->connection->draining = true;
                    else
                        eraseCandidate(*it->second);
                }
            }
            return Bytes("ok advertising=0 pairing=0\n");
        }
        const bool add = std::ranges::find(tokens, "add") != tokens.end() || request->forcePair ||
                         request->postRemove || entries.empty();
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

    ControlReply remove(Entry& target) {
        if ((removal && !removal->result) || !candidateId.empty())
            return Bytes("error another topology operation is in progress\n");
        if (settingsConflict)
            return Bytes("error conflicting device Settings; removal refused\n");
        if (!target.peer.valid || !target.peer.confirmed)
            return Bytes("error target is not a confirmed peer\n");
        const auto current = decodeSettings(settingsBody);
        const auto codec = w::ProtocolContext::create(identity);
        if (!current || !codec)
            return Bytes("error complete device Settings unavailable\n");
        // Saved authorization and native topology must identify the same hosts;
        // never remove by a reused channel alone.
        for (const auto& peer : saved.peers) {
            const auto row = std::ranges::find_if(current->rows, [&](const auto& row) {
                return row.channel == peer.peerChannel && row.hostName == peer.peerHostName;
            });
            if (row == current->rows.end())
                return Bytes("error saved peers and device topology disagree\n");
        }
        const auto bodies = codec.value().hostRemovalBodies(*current, config.localHostName,
            static_cast<std::uint32_t>(config.localChannel), target.peer.peerHostName, target.peer.peerChannel);
        if (!bodies)
            return Bytes("error ") + bodies.error().message() + "\n";
        std::vector<Connection*> recipients;
        for (const auto& [id, entry] : entries) {
            if (!entry->connection)
                continue; // Native broadcasts to existing peer connections.
            auto& c = *entry->connection;
            if (!connected(*entry) || !ready(*entry) || c.writer->failed() ||
                c.writer->pendingBytes() > std::size_t{64} * 1024 * 1024 - 8192)
                return Bytes("error a peer transport cannot accept the removal broadcast\n");
            recipients.push_back(&c);
        }
        if (recipients.empty())
            return Bytes("error no established connection for native removal; saved peers retained\n");
        // Exactly the same inner Settings goes to each independent crypto/FIFO.
        // No packet, owner or speculative InitiateFlow follow-up is synthesized.
        unsigned queued = 0;
        for (auto* c : recipients) {
            const auto sent = c->protocol->sendSettingsSnapshot(bodies.value().broadcastBody);
            if (!sent || !sent.value()) {
                settingsConflict = queued != 0;
                return queued == 0 ? Bytes("error removal not queued; saved peers retained\n") :
                    Bytes("error partial removal broadcast; remote state unconfirmed; saved peers retained\n");
            }
            ++queued;
        }
        removal = std::make_shared<Removal>(Removal{
            target.peer.peerId, {target.peer.peerId}, bodies.value().localBody, now.monotonic + 250ms, queued, {},
        });
        suppressRemoved();
        const auto pending = removal;
        return PendingControlReply{
            .expiresAt = now.monotonic + 12s,
            .poll = [pending](Clock::time_point) { return pending->result; },
        };
    }

    void suppressRemoved() {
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

    void stageReceivedRemovals() {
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
                // Receiving our own departure supersedes a local specific-row
                // edit. Keep the original control completion, union revocations.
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
                    {}, std::move(ids), change.localBody, now.monotonic + 250ms, 0, {},
                });
            }
            suppressRemoved();
        }
    }

    void finishRemoval() {
        if (!removal || removal->result || now.monotonic < removal->deadline)
            return;
        auto value = saved;
        for (const auto& id : removal->peerIds) {
            const auto target = std::ranges::find_if(value.peers, [&](const auto& peer) {
                return peer.peerId == id;
            });
            if (target == value.peers.end())
                continue;
            auto removedPeer = *target;
            value.peers.erase(target);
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
            value.preferredPeerChannel = value.peers.empty() ? std::nullopt :
                std::optional(value.peers.front().peerChannel);
        }
        auto applied = decodeSettings(removal->localBody);
        if (applied) {
            // Concurrent removal notices cannot reinsert any of the rows
            // already revoked by the same transaction.
            for (auto& row : applied->rows)
                if (!row.hostName.empty() && std::ranges::any_of(value.removedPeers, [&](const auto& old) {
                        return row.channel == old.peerChannel && row.hostName == old.peerHostName;
                    }))
                    row.hostName.clear();
            const auto codec = w::ProtocolContext::create(identity);
            if (codec)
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
            return; // Runtime suppression prevents automatic resurrection.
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
            const auto peer = std::ranges::find_if(saved.peers, [&](const auto& value) { return value.peerId == id; });
            if (peer != saved.peers.end())
                entry->peer = *peer;
            if (entry->connection && entry->connection->protocol) {
                static_cast<void>(entry->connection->protocol->useLocalSettingsSnapshot(settingsBody));
                entry->connection->protocol->holdSettingsEdits(false);
            }
        }
        removal->result = "ok peer removed peer-id=" + removal->peerId + " remoteConfirmed=0 recipients=" +
                          std::to_string(removal->recipients) + "\n";
    }

    ControlReply control(const Args& tokens) {
        if (tokens.empty() || tokens.front() == "status")
            return status();
        const auto& verb = tokens.front();
        if (verb == "advertise")
            return advertise(tokens);
        if (verb == "scan") {
            const auto duration = tokenValue(tokens, "timeout-ms");
            auto parsed = duration.empty() ? std::optional<int>(3000) : parseInt(duration);
            if (const auto seconds = tokenValue(tokens, "seconds"); duration.empty() && !seconds.empty()) {
                const auto value = parseDouble(seconds);
                parsed = value && std::isfinite(*value) && *value > 0 && *value <= 30 ?
                    std::optional(static_cast<int>(*value * 1000)) : std::nullopt;
            }
            if (!parsed || *parsed <= 0 || *parsed > 30000 || !services.scan)
                return Bytes("error invalid/unavailable scan\n");
            return services.scan(*parsed, std::ranges::find(tokens, "passive") == tokens.end(),
                                 std::ranges::find(tokens, "debug") != tokens.end());
        }
        if (removal && !removal->result && (verb == "device" || verb == "reload-devices" ||
            verb == "refresh-devices" || verb == "peer-enable" || verb == "peer-disable"))
            return Bytes("error a topology removal is in progress\n");
        if (verb == "service-enable" || verb == "enable" || verb == "flow-enable" ||
            verb == "service-disable" || verb == "disable" || verb == "flow-disable") {
            enabled = verb == "service-enable" || verb == "enable" || verb == "flow-enable";
            if (services.setEnabled)
                services.setEnabled(enabled);
            for (auto& [id, entry] : entries)
                if (entry->connection && entry->connection->protocol)
                    entry->connection->protocol->setEnabled(enabled && entry->peer.enabled);
            if (!enabled)
                handoffPending = false;
            return enabled ? Bytes("ok flowEnabled=1\n") : Bytes("ok flowEnabled=0\n");
        }
        if (verb == "device" || verb == "reload-devices" || verb == "refresh-devices") {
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
                    protocol.updateHostState(entry->peer, keyboardChannel, keyboardTail, identity.keyboard,
                                             keyboardSerial);
                    if (settingsConflict || (!settingsBody.empty() && !protocol.useLocalSettingsSnapshot(settingsBody)))
                        return Bytes("error device Settings conflict; refresh refused\n");
                    const auto result = protocol.refreshSettings();
                    if (!result)
                        return Bytes("error device mappings reloaded; peer Settings refresh incomplete\n");
                }
            }
            return Bytes("ok device mappings refreshed\n");
        }
        if (verb != "switch" && verb != "peer-enable" && verb != "peer-disable" &&
            verb != "unpair" && verb != "clipboard" && verb != "clip")
            return Bytes("error unknown command\n");
        std::string message;
        auto* entry = target(tokens, verb == "switch" || verb == "clipboard" || verb == "clip",
                             &message);
        if (!entry)
            return message;
        if (verb == "unpair") {
            return remove(*entry);
        }
        if (verb == "peer-enable" || verb == "peer-disable") {
            const bool on = verb == "peer-enable";
            if (!connected(*entry)) {
                auto value = saved;
                const auto found = std::ranges::find_if(value.peers, [&](const auto& peer) {
                    return peer.peerId == entry->peer.peerId;
                });
                if (found == value.peers.end())
                    return Bytes("error peer is not saved\n");
                found->enabled = on;
                if (!commit(std::move(value)))
                    return Bytes("error failed to persist peer enabled state\n");
                entry->peer.enabled = on;
            } else {
                if (settingsConflict)
                    return Bytes("error conflicting device Settings; explicit edit refused\n");
                if (!settingsBody.empty() &&
                    !entry->connection->protocol->useLocalSettingsSnapshot(settingsBody))
                    return Bytes("error stale/incompatible device Settings; peer edit refused\n");
                const auto result = entry->connection->protocol->updatePeerSettings(on);
                if (!result)
                    return Bytes("error failed to update peer Settings: ") + result.error().message() + "\n";
                if (result.value() == s::PeerSettingsOutcome::AppliedButNotPersisted)
                    return Bytes("error peer Settings sent but persistence failed\n");
            }
            return on ? Bytes("ok peer enabled\n") : Bytes("ok peer disabled\n");
        }
        auto& connection = *entry->connection;
        if (verb == "switch") {
            if (!enabled || !entry->peer.enabled || !entry->peer.confirmed || !ready(*entry))
                return Bytes("error destination is disabled or not ready\n");
            if (handoffPending)
                return Bytes("error another host switch is awaiting acknowledgement\n");
            auto request = parseControlSwitchRequest(tokens, &message);
            if (!request)
                return Bytes("error ") + message + "\n";
            const auto requestText = tokenValue(tokens, "request-id");
            const auto tag = requestText.empty() ? std::optional<std::uint64_t>(connection.request + 1) :
                                                  unsignedValue(requestText);
            if (!tag || *tag == 0)
                return Bytes("error invalid switch request-id\n");
            connection.request = *tag;
            connection.hidPolicy = request->hid;
            handoffPeer = entry->peer.peerId;
            handoffConnection = connection.generation;
            handoffRequest = *tag;
            handoffPending = true;
            handoffDeadline = now.monotonic + 5s;
            const auto sent = connection.protocol->submitSwitch({
                .direction = request->direction, .position = static_cast<float>(request->position),
                .count = request->count, .adaptiveRetry = request->adaptiveRetry,
                .notBefore = {}, .tag = *tag,
            }, now);
            if (!sent || sent.value() == s::SwitchSubmission::TransportRejected) {
                handoffPending = false;
                handoffPeer.clear();
                return Bytes("error failed to queue host switch\n");
            }
            return Bytes("ok switch requested peer-id=") + entry->peer.peerId +
                   " connection=" + std::to_string(connection.generation) +
                   " request-id=" + std::to_string(*tag) + "\n";
        }
        if (!enabled || !entry->peer.enabled || !entry->peer.confirmed || !ready(*entry))
            return Bytes("error clipboard destination is not enabled/paired\n");
        const auto expectedClipboard = tokenValue(tokens, "clipboardId");
        if (!expectedClipboard.empty() && std::ranges::find(tokens, "pull") != tokens.end()) {
            const auto& clipboard = connection.clipboard;
            const auto& actual = clipboard.remoteFileClipboardId.empty() ?
                clipboard.remoteClipboardId : clipboard.remoteFileClipboardId;
            if (expectedClipboard != actual)
                return Bytes("error stale clipboard selection\n");
        }
        // Qualified transfers stay pinned to their connection. A peer's offer
        // can never redirect another peer's multi-request desktop transaction.
        auto dispatcher = legacyDispatcher(*entry, connection.clipboard);
        const auto reply = dispatcher.handleServerControl(tokens, connected(*entry), ready(*entry),
            entry->peer.peerHostName, true, entry->peer.peerChannel,
            static_cast<int>(connection.protocol->snapshot().frames), connection.protocol->sessionKeyId(), {}, {});
        const auto qualify = [&](Bytes bytes) {
            if (!bytes.empty() && bytes.back() == '\n')
                bytes.pop_back();
            return bytes + " peer-id=" + entry->peer.peerId + " connection=" +
                   std::to_string(connection.generation) + "\n";
        };
        if (const auto* bytes = std::get_if<Bytes>(&reply))
            return qualify(*bytes);
        if (const auto* pending = std::get_if<PendingControlReply>(&reply))
            return *pending;
        std::string clipboardMessage;
        if (std::get<ControlAction>(reply) == ControlAction::AdvertiseClipboardFiles)
            return qualify(sendClipboardFileControlFrames(*connection.writer, connection.protocol->sessionKeyId(),
                connection.protocol->sessionKey(), config.localHostName, connection.clipboard, tokens, &clipboardMessage));
        return qualify(sendClipboardControlFrames(*connection.writer, connection.protocol->sessionKeyId(),
            connection.protocol->sessionKey(), config.localHostName, connection.clipboard, tokens, &clipboardMessage));
    }
};

PeerDaemon::PeerDaemon(ServeConfig config, PersistedPeersState saved, Services services,
                       std::ostream& out, std::ostream& err)
    : impl_(std::make_unique<Impl>(std::move(config), std::move(saved), std::move(services), out, err)) {}
PeerDaemon::~PeerDaemon() = default;

bool PeerDaemon::accept(UniqueFd socket, const std::string& address, s::SessionTime now) {
    impl_->now = now;
    auto* entry = impl_->byAddress(address);
    if (impl_->blocked(address) && (!entry || !entry->candidate || impl_->pairingAddress != address))
        return false;
    if (impl_->legacyGuard && (!entry || !entry->candidate))
        return false;
    if (!entry) {
        if (impl_->blocked(address) || impl_->legacyGuard)
            return false;
        entry = impl_->candidate(address);
    }
    return entry && impl_->attach(*entry, {std::move(socket), false}, false);
}

void PeerDaemon::advance(s::SessionTime now) {
    auto& i = *impl_;
    i.now = now;
    i.finishRemoval();
    if (i.handoffPending && now.monotonic >= i.handoffDeadline) {
        i.handoffPending = false;
        const auto peer = i.entries.find(i.handoffPeer);
        if (peer != i.entries.end() && peer->second->connection &&
            peer->second->connection->generation == i.handoffConnection &&
            peer->second->connection->protocol)
            peer->second->connection->protocol->setEnabled(false); // Cancels this request before late ACKs.
        // Keep the target identity as clipboard provenance, never claim an ACK.
        i.err << "host switch acknowledgement timed out; destination unchanged\n";
    }
    for (auto& [id, entryPtr] : i.entries) {
        auto& entry = *entryPtr;
        if (entry.candidate && !entry.connection && (!i.candidateAuthorized ||
            (now.monotonic >= i.pairingUntil && !entry.continuation))) {
            i.eraseCandidate(entry);
            continue;
        }
        if (!entry.connection && !entry.discard && now.monotonic >= entry.nextConnect && i.services.connect &&
            !entry.suppressed &&
            (entry.candidate || (entry.reconnect.savedPeerReconnectEnabled && !i.legacyGuard))) {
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
                    const auto result = protocol.advance(now, busy ? s::TickMode::TransportBusy : s::TickMode::TransportIdle);
                    if (!result || result.value() == s::SessionProgress::Closed)
                        c.draining = true;
                }
                if (protocol.ownership().revision() != c.ownerRevision) {
                    c.ownerRevision = protocol.ownership().revision();
                    entry.flow.ownership = protocol.ownership();
                    if (i.services.ownerChanged)
                        i.services.ownerChanged(protocol.ownership());
                }
                if ((c.outbound && protocol.snapshot().phaseComplete) ||
                    freshPairingSettingsWaitExpired(c.mode, protocol.snapshot(),
                        std::chrono::duration_cast<std::chrono::milliseconds>(now.monotonic - c.began).count()))
                    c.draining = true;
            }
            if ((!c.draining && !serviceClipboardSession(*c.writer, protocol.sessionKeyId(), protocol.sessionKey(),
                                          i.config.localHostName, c.clipboard, i.err)) || !c.writer->flush())
                c.retired = true;
            if (c.draining && !c.writer->pending() && (!c.closeAfter || now.monotonic >= *c.closeAfter))
                c.retired = true;
            if (c.draining && c.closeAfter && now.monotonic >= *c.closeAfter + 2s)
                c.retired = true; // Bounded FIFO draining, never proof of receipt.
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

ControlReply PeerDaemon::control(const Args& tokens) { return impl_->control(tokens); }

bool PeerDaemon::discovered(const std::string& address, const std::optional<std::uint32_t>& channel,
                             const std::string& hostName, bool initiate) {
    auto& i = *impl_;
    auto* entry = i.byAddress(address);
    if (i.blocked(address, hostName) && (!entry || !entry->candidate || i.pairingAddress != address))
        return false;
    if (!entry && !hostName.empty()) {
        for (const auto& [id, candidate] : i.entries) {
            if (candidate->peer.peerHostName == hostName && (!channel ||
                *channel == candidate->peer.peerChannel || *channel == candidate->peer.peerChannel + 1)) {
                if (entry)
                    return false;
                entry = candidate.get();
            }
        }
    }
    if (entry) {
        if (entry->peer.peerAddress != address) {
            if (entry->connection)
                return entry->reconnect.savedPeerPresenceEnabled; // Do not migrate active transports.
            auto updated = entry->peer;
            updated.peerAddress = address;
            auto value = i.saved;
            const auto found = std::ranges::find_if(value.peers, [&](const auto& peer) {
                return peer.peerId == entry->peer.peerId;
            });
            if (found != value.peers.end()) {
                *found = updated;
                if (i.commit(std::move(value)))
                    entry->peer = std::move(updated);
            }
        }
        if (entry->reconnect.savedPeerReconnectEnabled && !entry->connection && initiate)
            entry->nextConnect = std::min(entry->nextConnect, i.now.monotonic);
        return !i.legacyGuard && (entry->candidate || entry->reconnect.savedPeerPresenceEnabled ||
                                  entry->reconnect.reconnectEnabled);
    }
    if (!i.config.peerAddress.empty() && i.config.peerAddress != address)
        return false;
    if (initiate)
        return i.candidate(address) != nullptr;
    return i.candidateAuthorized && i.now.monotonic < i.pairingUntil;
}

void PeerDaemon::updateKeyboard(std::uint32_t channel, Bytes identity, Bytes serial, Bytes tail) {
    impl_->keyboardChannel = channel;
    impl_->identity.keyboard = std::move(identity);
    impl_->keyboardSerial = std::move(serial);
    impl_->keyboardTail = std::move(tail);
}
void PeerDaemon::observeMouse(std::optional<bool> local) { impl_->mouseLocal = local; }
std::vector<int> PeerDaemon::descriptors() const {
    std::vector<int> result;
    for (const auto& [id, entry] : impl_->entries)
        if (entry->connection)
            result.push_back(entry->connection->socket.get());
    return result;
}
int PeerDaemon::waitMs(s::SessionTime now, int maximum) const {
    int wait = std::clamp(maximum, 0, 50);
    for (const auto& [id, entry] : impl_->entries) {
        if (!entry->connection || !entry->connection->protocol)
            continue;
        const auto& c = *entry->connection;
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
    return std::ranges::any_of(impl_->entries, [](const auto& item) { return bool(item.second->connection); });
}
std::uint64_t PeerDaemon::totalFrames() const {
    auto count = impl_->frames;
    for (const auto& [id, entry] : impl_->entries)
        if (entry->connection && entry->connection->protocol)
            count += entry->connection->protocol->snapshot().frames;
    return count;
}
const PersistedPeersState& PeerDaemon::peers() const { return impl_->saved; }

}  // namespace logi::flow::cli
