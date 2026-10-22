#include "logi/flow/cli/PeerState.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/SocketUtil.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <fcntl.h>
#include <map>
#include <sstream>
#include <unistd.h>

namespace logi::flow::cli {

namespace {

[[nodiscard]] std::string valueOrEmpty(const std::map<std::string, std::string>& values, const std::string& key) {
    const auto it = values.find(key);
    return it != values.end() ? it->second : std::string{};
}

[[nodiscard]] bool isValidPeerState(const PersistedPeerState& state) {
    in_addr ignored{};
    return !state.peerAddress.empty() && parseIp(state.peerAddress, &ignored) && state.peerChannel <= 255;
}

[[nodiscard]] PersistedPeerState parsePeerStateFromValues(const std::map<std::string, std::string>& values,
                                                          const std::string& prefix) {
    PersistedPeerState state;
    state.peerAddress = valueOrEmpty(values, prefix + "peerAddress");
    state.peerHostName = valueOrEmpty(values, prefix + "peerHostName");
    state.localHostName = valueOrEmpty(values, prefix + "localHostName");
    if (auto v = parseInt(valueOrEmpty(values, prefix + "localChannel"));
        v.has_value() && v.value() >= 0) {
        state.localChannel = static_cast<std::uint32_t>(v.value());
    }
    const auto peerChannel = parseInt(valueOrEmpty(values, prefix + "peerChannel"));
    if (!peerChannel || *peerChannel < 0 || *peerChannel > 255)
        return state;
    state.peerChannel = static_cast<std::uint32_t>(*peerChannel);
    if (auto v = parseInt(valueOrEmpty(values, prefix + "settingsCounter"));
        v.has_value() && v.value() >= 0) {
        state.settingsCounter = static_cast<std::uint32_t>(v.value());
    }
    if (const auto it = values.find(prefix + "confirmed"); it != values.end())
        state.confirmed = (it->second == "true" || it->second == "1");
    if (const auto it = values.find(prefix + "enabled"); it != values.end())
        state.enabled = (it->second == "true" || it->second == "1");
    state.valid = isValidPeerState(state);
    return state;
}

void upsertPeer(std::vector<PersistedPeerState>* peers, const PersistedPeerState& state) {
    if (!peers || !isValidPeerState(state))
        return;

    auto matchesPeer = [&](const PersistedPeerState& existing) {
        if (existing.peerChannel == state.peerChannel)
            return true;
        if (!existing.peerAddress.empty() && existing.peerAddress == state.peerAddress)
            return true;
        return !existing.peerHostName.empty() && !state.peerHostName.empty() && existing.peerHostName == state.peerHostName;
    };

    auto it = std::find_if(peers->begin(), peers->end(), matchesPeer);
    if (it != peers->end()) {
        *it = state;
    } else {
        peers->push_back(state);
    }

    std::sort(peers->begin(), peers->end(), [](const PersistedPeerState& left, const PersistedPeerState& right) {
        if (left.peerChannel != right.peerChannel)
            return left.peerChannel < right.peerChannel;
        if (left.peerHostName != right.peerHostName)
            return left.peerHostName < right.peerHostName;
        return left.peerAddress < right.peerAddress;
    });
}

[[nodiscard]] PersistedPeerState preferredPeerState(const PersistedPeersState& state) {
    if (state.preferredPeerChannel.has_value()) {
        const auto it = std::find_if(state.peers.begin(), state.peers.end(), [&](const PersistedPeerState& peer) {
            return peer.peerChannel == state.preferredPeerChannel.value();
        });
        if (it != state.peers.end())
            return *it;
    }
    if (!state.peers.empty())
        return state.peers.front();
    return {};
}

void writePeer(std::ostream& out, const PersistedPeerState& peer, std::size_t index) {
    const std::string prefix = "peer" + std::to_string(index) + ".";
    out << prefix << "peerAddress=" << peer.peerAddress << "\n"
        << prefix << "peerHostName=" << peer.peerHostName << "\n"
        << prefix << "localHostName=" << peer.localHostName << "\n"
        << prefix << "localChannel=" << peer.localChannel << "\n"
        << prefix << "peerChannel=" << peer.peerChannel << "\n"
        << prefix << "settingsCounter=" << peer.settingsCounter << "\n"
        << prefix << "confirmed=" << (peer.confirmed ? "true" : "false") << "\n"
        << prefix << "enabled=" << (peer.enabled ? "true" : "false") << "\n";
}

bool writeSnapshotAtomically(const std::filesystem::path& path, const std::string& contents) {
    auto temporary = (path.parent_path() / ("." + path.filename().string() + ".tmp.XXXXXX")).string();
    UniqueFd file(mkostemp(temporary.data(), O_CLOEXEC));
    if (!file)
        return false;
    struct Cleanup {
        const std::string& path;
        ~Cleanup() { (void)unlink(path.c_str()); }
    } cleanup{temporary};
    std::size_t written = 0;
    while (written < contents.size()) {
        const auto n = write(file.get(), contents.data() + written,
                             std::min<std::size_t>(contents.size() - written, 65536));
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return false;
        written += static_cast<std::size_t>(n);
    }
    int synced;
    do {
        synced = fsync(file.get());
    } while (synced < 0 && errno == EINTR);
    if (synced < 0 || close(file.release()) != 0)
        return false;
    // A sibling temporary file makes replacement atomic. Failures before rename
    // leave the previous snapshot intact. Directory durability across power loss
    // is not promised by this API.
    std::error_code ec;
    std::filesystem::rename(temporary, path, ec);
    return !ec;
}

}  // namespace

std::string defaultPeerStateFilePath() {
    if (const char* xdg = std::getenv("XDG_STATE_HOME"); xdg && *xdg)
        return std::string(xdg) + "/logi-flow-cli/paired-peer.conf";
    if (const char* home = std::getenv("HOME"); home && *home)
        return std::string(home) + "/.local/state/logi-flow-cli/paired-peer.conf";
    return ".logi-flow-paired-peer.conf";
}

PersistedPeersState loadPeerStates(const std::string& path) {
    PersistedPeersState state;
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

    if (auto v = parseInt(valueOrEmpty(values, "preferredPeerChannel"));
        v.has_value() && v.value() >= 0) {
        state.preferredPeerChannel = static_cast<std::uint32_t>(v.value());
    }

    bool hasIndexedPeers = false;
    for (const auto& [key, _] : values) {
        if (key.rfind("peer0.", 0) == 0 || key.rfind("peer1.", 0) == 0 || key.rfind("peer2.", 0) == 0) {
            hasIndexedPeers = true;
            break;
        }
    }

    if (hasIndexedPeers) {
        int peerCount = 0;
        if (auto v = parseInt(valueOrEmpty(values, "peerCount")); v.has_value() && v.value() >= 0)
            peerCount = v.value();
        for (int i = 0; i < peerCount; ++i) {
            PersistedPeerState peer = parsePeerStateFromValues(values, "peer" + std::to_string(i) + ".");
            if (peer.valid)
                upsertPeer(&state.peers, peer);
        }
    } else {
        PersistedPeerState peer = parsePeerStateFromValues(values, "");
        if (peer.valid) {
            upsertPeer(&state.peers, peer);
            state.preferredPeerChannel = peer.peerChannel;
        }
    }

    if (state.preferredPeerChannel.has_value()) {
        const bool preferredPresent =
            std::any_of(state.peers.begin(), state.peers.end(), [&](const PersistedPeerState& peer) {
                return peer.peerChannel == state.preferredPeerChannel.value();
            });
        if (!preferredPresent)
            state.preferredPeerChannel.reset();
    }

    return state;
}

bool savePeerStates(const std::string& path, const PersistedPeersState& state) {
    if (path.empty())
        return false;

    std::error_code ec;
    const auto parent = std::filesystem::path(path).parent_path();
    if (!parent.empty() && !std::filesystem::create_directories(parent, ec) && ec)
        return false;

    if (state.peers.empty())
        return removePeerStateFile(path);

    std::ostringstream out;
    if (state.preferredPeerChannel.has_value())
        out << "preferredPeerChannel=" << state.preferredPeerChannel.value() << "\n";
    out << "peerCount=" << state.peers.size() << "\n";
    for (std::size_t i = 0; i < state.peers.size(); ++i)
        writePeer(out, state.peers[i], i);
    return out && writeSnapshotAtomically(path, out.str());
}

PersistedPeerState loadPeerState(const std::string& path) {
    return preferredPeerState(loadPeerStates(path));
}

bool savePeerState(const std::string& path, const PersistedPeerState& state) {
    if (path.empty() || !state.valid || !isValidPeerState(state))
        return false;

    PersistedPeersState peersState = loadPeerStates(path);
    upsertPeer(&peersState.peers, state);
    peersState.preferredPeerChannel = state.peerChannel;
    return savePeerStates(path, peersState);
}

bool removePeerState(const std::string& path, const PersistedPeerState& state) {
    if (path.empty())
        return false;

    PersistedPeersState peersState = loadPeerStates(path);
    const auto oldSize = peersState.peers.size();
    peersState.peers.erase(std::remove_if(peersState.peers.begin(), peersState.peers.end(),
                                          [&](const PersistedPeerState& existing) {
                                              if (state.valid && existing.peerChannel == state.peerChannel)
                                                  return true;
                                              if (!state.peerAddress.empty() && existing.peerAddress == state.peerAddress)
                                                  return true;
                                              return !state.peerHostName.empty() &&
                                                     existing.peerHostName == state.peerHostName;
                                          }),
                           peersState.peers.end());
    if (peersState.peers.size() == oldSize)
        return false;

    if (peersState.peers.empty())
        return removePeerStateFile(path);

    if (peersState.preferredPeerChannel.has_value()) {
        const bool preferredStillPresent =
            std::any_of(peersState.peers.begin(), peersState.peers.end(), [&](const PersistedPeerState& peer) {
                return peer.peerChannel == peersState.preferredPeerChannel.value();
            });
        if (!preferredStillPresent)
            peersState.preferredPeerChannel = peersState.peers.front().peerChannel;
    }

    return savePeerStates(path, peersState);
}

bool removePeerStateFile(const std::string& path) {
    if (path.empty())
        return false;
    std::error_code ec;
    return std::filesystem::remove(path, ec) || !std::filesystem::exists(path, ec);
}

}  // namespace logi::flow::cli
