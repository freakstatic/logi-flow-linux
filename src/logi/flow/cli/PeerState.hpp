#pragma once

#include "logi/flow/session/PeerState.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace logi::flow::cli {

using PersistedPeerState = session::PeerState;

struct PersistedPeersState {
    std::vector<PersistedPeerState> peers;
    std::optional<std::uint32_t> preferredPeerChannel;
    std::string preferredPeerId;
    // Exact peer removals survive restart without suppressing other peers.
    std::vector<PersistedPeerState> removedPeers;
};

[[nodiscard]] std::string defaultPeerStateFilePath();
[[nodiscard]] PersistedPeersState loadPeerStates(const std::string& path);
// Single-writer snapshot replacement: write/fsync/close a private sibling file,
// then rename atomically. A failure preserves the previous destination. This
// does not make multiple snapshots one transaction or guarantee directory
// durability across power loss.
[[nodiscard]] bool savePeerStates(const std::string& path, const PersistedPeersState& state);
[[nodiscard]] PersistedPeerState loadPeerState(const std::string& path);
[[nodiscard]] bool savePeerState(const std::string& path, const PersistedPeerState& state);
[[nodiscard]] bool removePeerState(const std::string& path, const PersistedPeerState& state);
[[nodiscard]] bool removePeerStateFile(const std::string& path);
[[nodiscard]] bool validPeerId(const std::string& id);
[[nodiscard]] std::string legacyPeerId(const PersistedPeerState& peer);
// Registry operations never select/replace a different record by channel/IP.
[[nodiscard]] bool savePeerRecord(const std::string& path, const PersistedPeerState& peer, bool select = false);
[[nodiscard]] bool removePeerRecord(const std::string& path, const std::string& peerId);

}  // namespace logi::flow::cli
