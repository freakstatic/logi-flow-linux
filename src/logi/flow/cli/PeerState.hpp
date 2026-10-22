#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace logi::flow::cli {

struct PersistedPeerState {
    bool valid = false;
    // A valid address/channel can be used to finish a saved-peer handshake,
    // but it is not a paired peer until Settings confirms both rows.
    bool confirmed = true;
    std::string peerAddress;
    std::string peerHostName;
    std::string localHostName;
    std::uint32_t localChannel = 0;
    std::uint32_t peerChannel = 0;
    std::uint32_t settingsCounter = 0;
    bool enabled = true;
};

struct PersistedPeersState {
    std::vector<PersistedPeerState> peers;
    std::optional<std::uint32_t> preferredPeerChannel;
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

}  // namespace logi::flow::cli
