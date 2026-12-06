#pragma once

#include "logi/flow/lib/session/FlowSession.hpp"
#include "logi/flow/lib/session/SessionSettings.hpp"

#include <chrono>
#include <span>

namespace logi::flow::session {

inline constexpr std::chrono::milliseconds kGroupRemovalGrace{250};

struct PeerGroupState {
    std::vector<PeerState> peers;
    std::optional<std::uint32_t> preferredPeerChannel;
    std::string preferredPeerId;
    std::vector<PeerState> removedPeers;
};

[[nodiscard]] bool removeSavedGroupPeers(PeerGroupState& group, std::span<const std::string> ids);
void clearRemovedGroupRows(lib::DecodedSettings& table, std::span<const PeerState> removedPeers);

struct GroupRemoval {
    std::vector<std::string> peerIds;
    Bytes localBody;
    Clock::time_point deadline{};

    [[nodiscard]] static GroupRemoval begin(std::vector<std::string> ids, Bytes body, Clock::time_point now);
    void merge(const lib::ProtocolIdentity& identity, std::span<const std::string> ids,
               const SettingsRemovalApplied& change, Clock::time_point now);

    [[nodiscard]] std::optional<PeerGroupState> prepareCommit(const lib::ProtocolIdentity& identity,
                                                              const PeerGroupState& saved, Clock::time_point now);
};

enum class GroupSettingsDecision {
    Accept,
    Stale,
    Conflict
};

[[nodiscard]] GroupSettingsDecision reconcileGroupSettings(const lib::DecodedSettings& current,
                                                           const lib::DecodedSettings& incoming);

struct SettingsBroadcastResult {
    std::size_t queued{0};
    std::optional<core::Error> failure;
};

[[nodiscard]] SettingsBroadcastResult broadcastGroupSettings(std::span<FlowSession* const> recipients,
                                                             const Bytes& body);

[[nodiscard]] std::vector<std::string> groupRemovalPeerIds(std::span<const PeerState> peers,
                                                           const SettingsRemovalApplied& change);

[[nodiscard]] core::Result<bool> placeHorizontalGroupPeer(lib::DecodedSettings& table,
                                                          const SettingsPeerContext& target, const PeerState& other,
                                                          bool requireOther, bool right);

}
