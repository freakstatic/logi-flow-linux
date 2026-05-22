#pragma once

#include <cstdint>
#include <string>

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

[[nodiscard]] std::string defaultPeerStateFilePath();
[[nodiscard]] PersistedPeerState loadPeerState(const std::string& path);
[[nodiscard]] bool savePeerState(const std::string& path, const PersistedPeerState& state);
[[nodiscard]] bool removePeerStateFile(const std::string& path);

}  // namespace logi::flow::cli
