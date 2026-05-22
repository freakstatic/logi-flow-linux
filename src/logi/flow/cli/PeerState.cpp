#include "logi/flow/cli/PeerState.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/SocketUtil.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>

namespace logi::flow::cli {

std::string defaultPeerStateFilePath() {
    if (const char* xdg = std::getenv("XDG_STATE_HOME"); xdg && *xdg)
        return std::string(xdg) + "/logi-flow-cli/paired-peer.conf";
    if (const char* home = std::getenv("HOME"); home && *home)
        return std::string(home) + "/.local/state/logi-flow-cli/paired-peer.conf";
    return ".logi-flow-paired-peer.conf";
}

PersistedPeerState loadPeerState(const std::string& path) {
    PersistedPeerState state;
    std::ifstream in(path);
    if (!in)
        return state;

    std::map<std::string, std::string> values;
    std::string line;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#')
            continue;
        const auto eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        values[line.substr(0, eq)] = line.substr(eq + 1);
    }

    state.peerAddress = values["peerAddress"];
    state.peerHostName = values["peerHostName"];
    state.localHostName = values["localHostName"];
    if (auto v = parseInt(values["localChannel"]); v && *v >= 0)
        state.localChannel = static_cast<std::uint32_t>(*v);
    if (auto v = parseInt(values["peerChannel"]); v && *v > 0)
        state.peerChannel = static_cast<std::uint32_t>(*v);
    if (auto v = parseInt(values["settingsCounter"]); v && *v >= 0)
        state.settingsCounter = static_cast<std::uint32_t>(*v);
    if (auto it = values.find("enabled"); it != values.end())
        state.enabled = (it->second == "true" || it->second == "1");

    in_addr ignored{};
    state.valid = !state.peerAddress.empty() && parseIp(state.peerAddress, &ignored) && state.peerChannel > 0;
    return state;
}

bool savePeerState(const std::string& path, const PersistedPeerState& state) {
    if (path.empty() || !state.valid)
        return false;

    std::error_code ec;
    const auto parent = std::filesystem::path(path).parent_path();
    if (!parent.empty() && !std::filesystem::create_directories(parent, ec) && ec)
        return false;

    std::ofstream out(path, std::ios::trunc);
    if (!out)
        return false;

    out << "peerAddress=" << state.peerAddress << "\n"
        << "peerHostName=" << state.peerHostName << "\n"
        << "localHostName=" << state.localHostName << "\n"
        << "localChannel=" << state.localChannel << "\n"
        << "peerChannel=" << state.peerChannel << "\n"
        << "settingsCounter=" << state.settingsCounter << "\n"
        << "enabled=" << (state.enabled ? "true" : "false") << "\n";
    return bool(out);
}

bool removePeerStateFile(const std::string& path) {
    if (path.empty())
        return false;
    std::error_code ec;
    return std::filesystem::remove(path, ec) || !std::filesystem::exists(path, ec);
}

}  // namespace logi::flow::cli
