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

std::string defaultPeerStateFilePath();
PersistedPeerState loadPeerState(const std::string &path);
bool savePeerState(const std::string &path, const PersistedPeerState &state);
bool removePeerStateFile(const std::string &path);

} // namespace logi::flow::cli
