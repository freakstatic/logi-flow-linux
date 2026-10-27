#include "logi/flow/cli/PeerState.hpp"

#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

namespace {
namespace cli = logi::flow::cli;
namespace fs = std::filesystem;

void require(bool condition, const std::string& message) {
    if (!condition)
        throw std::runtime_error(message);
}

std::string readFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

struct TempDirectory {
    fs::path path;
    TempDirectory() {
        const auto base = fs::exists("/tmp/opencode") ? fs::path("/tmp/opencode") : fs::temp_directory_path();
        auto pattern = (base / "flow-peer-state-test-XXXXXX").string();
        require(mkdtemp(pattern.data()) != nullptr, "temporary directory failed");
        path = pattern;
    }
    ~TempDirectory() {
        std::error_code ignored;
        fs::remove_all(path, ignored); // Only this test's unique directory.
    }
};

cli::PersistedPeerState peer() {
    cli::PersistedPeerState state;
    state.valid = true;
    state.confirmed = false;
    state.peerAddress = "127.0.0.2";
    state.peerHostName = "windows-test";
    state.localHostName = "linux-test";
    state.peerChannel = 1;
    state.settingsCounter = 100;
    return state;
}

void testAtomicPeerSnapshots() {
    TempDirectory temp;
    const auto path = temp.path / "peer.conf";
    auto state = peer();
    require(cli::savePeerState(path.string(), state), "initial snapshot failed");
    const auto original = readFile(path);

    const auto child = fork();
    require(child >= 0, "writer fork failed");
    if (child == 0) {
        std::signal(SIGXFSZ, SIG_IGN);
        const rlimit limit{16, 16};
        if (setrlimit(RLIMIT_FSIZE, &limit) != 0)
            _exit(2);
        state.confirmed = true;
        state.settingsCounter = 101;
        // Force a partial write followed by EFBIG, without disk exhaustion or
        // production-only fault hooks. Limits apply only to this child.
        _exit(cli::savePeerState(path.string(), state) ? 1 : 0);
    }
    int status = 0;
    pid_t waited;
    do {
        waited = waitpid(child, &status, 0);
    } while (waited < 0 && errno == EINTR);
    require(waited == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
            "partial snapshot write was reported as successful");
    require(readFile(path) == original, "failed snapshot write destroyed the previous peer state");
    require(!cli::loadPeerState(path.string()).confirmed, "failed write confirmed persisted pairing");
    require(std::distance(fs::directory_iterator(temp.path), fs::directory_iterator{}) == 1,
            "failed write left a temporary snapshot");

    state.confirmed = true;
    state.settingsCounter = 102;
    require(cli::savePeerState(path.string(), state), "snapshot did not recover after write failure");
    const auto saved = cli::loadPeerState(path.string());
    require(saved.valid && saved.confirmed && saved.settingsCounter == 102, "replacement snapshot did not round trip");
    struct stat metadata{};
    require(stat(path.c_str(), &metadata) == 0 && (metadata.st_mode & 0777) == 0600,
            "snapshot is not private to its owner");

    const auto blocked = temp.path / "blocked.conf";
    fs::create_directory(blocked);
    std::ofstream(blocked / "marker") << "keep";
    require(!cli::savePeerState(blocked.string(), state), "failed snapshot rename was reported as successful");
    require(readFile(blocked / "marker") == "keep", "failed rename overwrote an existing directory");
    require(std::distance(fs::directory_iterator(temp.path), fs::directory_iterator{}) == 2,
            "failed rename left a temporary snapshot");

    auto other = state;
    other.peerChannel = 2;
    other.peerAddress = "127.0.0.3";
    other.peerHostName = "other-test";
    require(cli::savePeerState(path.string(), other), "second peer save failed");
    state.settingsCounter = 103;
    require(cli::savePeerState(path.string(), state), "existing peer update failed");
    require(cli::loadPeerStates(path.string()).peers.size() == 2, "atomic replacement lost another saved peer");
}

void testPeerChannelZero() {
    TempDirectory temp;
    const auto path = (temp.path / "peer.conf").string();
    auto zero = peer();
    zero.localChannel = 1;
    zero.peerChannel = 0;
    require(cli::savePeerState(path, zero), "channel-zero peer save failed");
    const auto loaded = cli::loadPeerState(path);
    require(loaded.valid && loaded.peerChannel == 0 && loaded.localChannel == 1,
            "channel-zero save returned success without persisting the peer");
    auto other = peer();
    other.peerChannel = 2;
    other.peerAddress = "127.0.0.3";
    other.peerHostName = "another";
    require(cli::savePeerState(path, other) && cli::savePeerState(path, zero), "zero preferred peer failed");
    require(cli::loadPeerStates(path).preferredPeerChannel == 0, "preferred channel zero was lost");
    require(cli::removePeerState(path, zero) && cli::loadPeerState(path).peerChannel == 2,
            "removing channel zero lost the wrong peer");
    const auto before = readFile(path);
    other.peerChannel = 0xffffffffu;
    require(!cli::savePeerState(path, other) && readFile(path) == before,
            "invalid peer save succeeded or damaged the previous snapshot");
    std::ofstream(path) << "peerAddress=127.0.0.2\npeerChannel=invalid\n";
    require(!cli::loadPeerState(path).valid, "malformed channel was mistaken for valid zero");
}

void testFullWidthCountersAndSparseIndexes() {
    TempDirectory temp;
    const auto path = (temp.path / "peer.conf").string();
    auto state = peer();
    for (const auto counter : {0x80000000U, std::numeric_limits<std::uint32_t>::max()}) {
        state.settingsCounter = counter;
        require(cli::savePeerState(path, state), "large counter save failed");
        require(cli::loadPeerState(path).settingsCounter == counter, "unsigned Settings counter was lost");
    }
    // Only visit entries actually present, even when a damaged count is huge.
    std::ofstream(path) << "peerCount=2147483647\n"
                           "peer20.peerAddress=127.0.0.2\npeer20.peerChannel=1\n"
                           "peer20.settingsCounter=4294967295\n";
    const auto loaded = cli::loadPeerStates(path);
    require(loaded.peers.size() == 1 && loaded.peers.front().settingsCounter == 0xffffffffU,
            "sparse indexed peer was not recovered");
}
}  // namespace

int main() {
    try {
        testAtomicPeerSnapshots();
        testPeerChannelZero();
        testFullWidthCountersAndSparseIndexes();
        std::cout << "peer snapshot persistence tests passed\n";
    } catch (const std::exception& error) {
        std::cerr << "peer snapshot persistence test failed: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
