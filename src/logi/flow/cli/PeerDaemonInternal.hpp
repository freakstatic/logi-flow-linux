// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "logi/flow/cli/AdvertisingState.hpp"
#include "logi/flow/cli/ClipboardSyncState.hpp"
#include "logi/flow/cli/HidSwitchPolicy.hpp"
#include "logi/flow/cli/PeerConnectionState.hpp"
#include "logi/flow/cli/PeerDaemon.hpp"
#include "logi/flow/cli/PeerFlowState.hpp"
#include "logi/flow/cli/SocketUtil.hpp"

#include <chrono>
#include <cstdint>
#include <iosfwd>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace logi::flow::cli {

namespace peer_daemon_detail {
namespace s = session;
namespace w = lib;

[[nodiscard]] std::optional<std::uint64_t> parseUnsignedToken(const std::string& text);
[[nodiscard]] std::string makeRandomHexId();
[[nodiscard]] bool sameDecodedSettings(const w::DecodedSettings& a, const w::DecodedSettings& b);
}  // namespace peer_daemon_detail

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
        session::SessionMode mode;
        std::unique_ptr<AsyncSessionWriter> writer;
        std::unique_ptr<session::FlowSession> protocol;
        ClipboardSyncState clipboard;
        HidSwitchPolicy hidPolicy;
        std::uint64_t request = 0;
        std::uint64_t ackRequest = 0;
        std::uint64_t ownerRevision = 0;
        std::uint32_t peerKeyboardChannel = lib::unsetSettingsKeyboardChannel();

        Connection(Impl& parent, Entry& peer, Dial dial, bool initiator, session::SessionTime now);
        bool start(session::SessionTime now);
    };

    struct Removal {
        std::string peerId;
        std::vector<std::string> peerIds;
        Bytes localBody;
        Clock::time_point deadline;
        unsigned recipients = 0;
        std::optional<Bytes> result;
    };

    ServeConfig config;
    PersistedPeersState saved;
    Services services;
    std::ostream& out;
    std::ostream& err;
    std::map<std::string, std::unique_ptr<Entry>> entries;
    lib::ProtocolIdentity identity = lib::legacyIdentitySnapshot();
    Bytes bootstrapId, bootstrapKey, settingsBody;
    std::uint32_t keyboardChannel = lib::unsetSettingsKeyboardChannel();
    Bytes keyboardSerial, keyboardTail;
    std::optional<bool> mouseLocal;
    bool enabled = true;
    bool settingsConflict = false;
    bool legacyGuard = false;
    std::uint64_t nextConnection = 0;
    std::uint64_t frames = 0;
    std::string instance = peer_daemon_detail::makeRandomHexId();
    std::string handoffPeer;
    std::uint64_t handoffConnection = 0;
    std::uint64_t handoffRequest = 0;
    bool handoffPending = false;
    Clock::time_point handoffDeadline{};
    std::shared_ptr<Removal> removal;
    std::vector<session::SettingsRemovalApplied> receivedRemovals;
    std::string candidateId;
    std::string pairingResultId;
    std::string pairingAddress;
    bool candidateAuthorized = false;
    Clock::time_point pairingUntil{};
    std::string discoveryPairingAddress;
    Clock::time_point discoveryPairingUntil{};
    session::SessionTime now = session::SessionTime::now();
    Clock::time_point started = now.monotonic;
    Clock::time_point nextPresence{};
    AdvertisingState advertising;

    Impl(ServeConfig cfg, PersistedPeersState peers, Services effects, std::ostream& output, std::ostream& errors);

    // Core registry, session effects, and connection lifecycle (PeerDaemon.cpp)
    [[nodiscard]] Entry* selected();
    [[nodiscard]] bool blocked(const std::string& address, const std::string& host = {}) const;
    [[nodiscard]] Entry* byAddress(const std::string& address);
    bool commit(PersistedPeersState value);
    bool persist(Connection& connection, PersistedPeerState peer);
    [[nodiscard]] std::optional<lib::DecodedSettings> decodeSettings(const Bytes& body) const;
    bool acceptTopology(const Connection& connection, const lib::DecodedSettings& incoming);
    void rememberSettings(Connection& connection, const Bytes& body);
    bool effect(Connection& connection, const session::SessionAction& action);
    bool handlePeerFlowMove(Connection& connection, const session::PeerFlowMove& value);
    void handleSwitchAcknowledged(Connection& connection, const session::SwitchAcknowledged& value);
    void handleSwitchDevice(Connection& connection, const session::SwitchDevice& value);
    void handleSessionEvent(Connection& connection, const session::SessionEvent& value);
    Entry* candidate(const std::string& address);
    bool attach(Entry& entry, Dial dial, bool outbound);
    [[nodiscard]] bool ready(const Entry& entry) const;
    [[nodiscard]] bool connected(const Entry& entry) const;
    void eraseCandidate(Entry& entry);
    void retire(Entry& entry);

    // Control dispatch, status formatting, pairing/advertising, and topology removal (PeerDaemonControl.cpp)
    [[nodiscard]] Bytes status();
    Entry* target(const Args& tokens, bool requireConnection, std::string* message);
    ControlReply advertise(const Args& tokens);
    ControlReply remove(Entry& target);
    void suppressRemoved();
    void stageReceivedRemovals();
    void finishRemoval();
    ControlReply control(const Args& tokens);
    ControlReply controlScan(const Args& tokens);
    ControlReply controlServiceToggle(const std::string& verb);
    ControlReply controlDeviceCommand(const std::string& verb, const Args& tokens);
    ControlReply controlPeerPlacement(Entry& entry, const Args& tokens);
    ControlReply controlPeerToggle(Entry& entry, bool enable);
    ControlReply controlSwitch(Entry& entry, const Args& tokens);
    ControlReply controlClipboard(Entry& entry, const Args& tokens);
};

}  // namespace logi::flow::cli
