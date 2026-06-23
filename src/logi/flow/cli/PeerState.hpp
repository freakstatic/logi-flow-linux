#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace logi::flow::cli {

struct PersistedPeerState {
    bool valid = false;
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
[[nodiscard]] bool savePeerStates(const std::string& path, const PersistedPeersState& state);
[[nodiscard]] PersistedPeerState loadPeerState(const std::string& path);
[[nodiscard]] bool savePeerState(const std::string& path, const PersistedPeerState& state);
[[nodiscard]] bool removePeerState(const std::string& path, const PersistedPeerState& state);
[[nodiscard]] bool removePeerStateFile(const std::string& path);

}  // namespace logi::flow::cli
