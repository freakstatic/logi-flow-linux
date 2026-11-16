#include "logi/flow/cli/PeerState.hpp"

#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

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
    require((fs::status(path).permissions() & fs::perms::all) == (fs::perms::owner_read | fs::perms::owner_write),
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

bool samePeer(const cli::PersistedPeerState& left, const cli::PersistedPeerState& right) {
    const auto fields = [](const auto& value) {
        return std::tie(value.peerId, value.valid, value.confirmed, value.enabled, value.peerAddress,
                        value.peerHostName, value.localHostName, value.localChannel, value.peerChannel,
                        value.settingsCounter);
    };
    return fields(left) == fields(right);
}

const cli::PersistedPeerState& exactPeer(const std::vector<cli::PersistedPeerState>& peers, const std::string& id) {
    require(std::ranges::count_if(peers, [&](const auto& value) { return value.peerId == id; }) == 1,
            "expected exactly one record for ID " + id);
    return *std::ranges::find_if(peers, [&](const auto& value) { return value.peerId == id; });
}

cli::PersistedPeerState identifiedPeer(const std::string& id, std::uint32_t channel,
                                     const std::string& address, const std::string& host) {
    auto state = peer();
    state.peerId = id;
    state.peerChannel = channel;
    state.peerAddress = address;
    state.peerHostName = host;
    return state;
}

std::string fixturePeer(const cli::PersistedPeerState& state, const std::string& prefix, bool includeId = true) {
    std::ostringstream out;
    if (includeId)
        out << prefix << "id=" << state.peerId << '\n';
    out << prefix << "peerAddress=" << state.peerAddress << '\n'
        << prefix << "peerHostName=" << state.peerHostName << '\n'
        << prefix << "localHostName=" << state.localHostName << '\n'
        << prefix << "localChannel=" << state.localChannel << '\n'
        << prefix << "peerChannel=" << state.peerChannel << '\n'
        << prefix << "settingsCounter=" << state.settingsCounter << '\n'
        << prefix << "confirmed=" << (state.confirmed ? "true" : "false") << '\n'
        << prefix << "enabled=" << (state.enabled ? "true" : "false") << '\n';
    return out.str();
}

void testLegacyIdentityMigration() {
    TempDirectory temp;
    const auto path = (temp.path / "legacy.conf").string();
    const auto original = peer();
    const auto legacy = fixturePeer(original, "", false);
    std::ofstream(path) << legacy;
    const auto first = cli::loadPeerStates(path);
    require(first.peers.size() == 1, "legacy single-peer state did not migrate");
    const auto id = first.peers.front().peerId;
    require(cli::validPeerId(id) && id == cli::legacyPeerId(original), "legacy ID was absent or nondeterministic");
    require(readFile(path) == legacy, "read-only legacy migration rewrote the snapshot");
    require(cli::loadPeerState(path).peerId == id, "repeated legacy load changed its ID");

    // A named legacy peer's ID must not depend on transient state or its IP.
    auto transient = original;
    transient.peerAddress = "127.0.0.9";
    transient.settingsCounter = 999;
    transient.confirmed = true;
    transient.enabled = false;
    require(cli::legacyPeerId(transient) == id, "legacy identity included transient pairing/address metadata");
    require(cli::savePeerStates(path, first), "migrated snapshot save failed");
    require(cli::loadPeerState(path).peerId == id, "load/save migration changed the legacy ID");
    auto migrated = cli::loadPeerState(path);
    migrated.settingsCounter = 123;
    require(cli::savePeerRecord(path, migrated), "exact-ID update rejected migrated legacy peer");
    require(cli::loadPeerState(path).peerId == id, "exact-ID save regenerated a migrated ID");

    const auto other = identifiedPeer("", 2, "127.0.0.3", "legacy-other");
    const auto indexed = (temp.path / "legacy-indexed.conf").string();
    std::ofstream(indexed) << "peerCount=2\npreferredPeerChannel=2\n"
                           << fixturePeer(other, "peer0.", false)
                           << fixturePeer(original, "peer1.", false);
    const auto loaded = cli::loadPeerStates(indexed);
    require(loaded.peers.size() == 2 && exactPeer(loaded.peers, id).peerAddress == original.peerAddress,
            "indexed legacy migration lost or reassigned a peer ID");
    const auto otherId = cli::legacyPeerId(other);
    require(id != otherId && cli::loadPeerState(indexed).peerId == otherId,
            "indexed legacy migration lost the channel-based preference");
    require(cli::savePeerStates(indexed, loaded), "indexed legacy migration save failed");
    const auto reloaded = cli::loadPeerStates(indexed);
    require(samePeer(exactPeer(reloaded.peers, id), exactPeer(loaded.peers, id)) &&
                samePeer(exactPeer(reloaded.peers, otherId), exactPeer(loaded.peers, otherId)),
            "indexed legacy IDs/records changed across restart");
}

void testPreferredIdentityAndExactUpdates() {
    TempDirectory temp;
    const auto path = (temp.path / "peers.conf").string();
    auto a = identifiedPeer("peer-A", 1, "127.0.0.2", "host-A");
    auto b = identifiedPeer("peer-B", 2, "127.0.0.3", "host-B");
    cli::PersistedPeersState state;
    state.peers = {b, a};
    state.preferredPeerId = b.peerId;
    state.preferredPeerChannel = a.peerChannel; // Deliberately disagrees with ID.
    require(cli::savePeerStates(path, state) && cli::loadPeerState(path).peerId == b.peerId,
            "preferred ID did not override channel/order");
    std::swap(a.peerChannel, b.peerChannel);
    state.peers = {a, b};
    state.preferredPeerChannel = a.peerChannel;
    require(cli::savePeerStates(path, state) && cli::loadPeerState(path).peerId == b.peerId,
            "channel changes/reorder reassigned preferred peer");

    // Update only B by ID, even when its old channel and IP no longer match.
    b.peerChannel = 3;
    b.peerAddress = "127.0.0.4";
    b.peerHostName = "renamed-B";
    b.settingsCounter = 1234;
    b.confirmed = true;
    b.enabled = false;
    const auto input = b;
    require(cli::savePeerRecord(path, b), "exact-ID endpoint/channel update failed");
    auto saved = cli::loadPeerStates(path);
    require(saved.peers.size() == 2 && samePeer(exactPeer(saved.peers, a.peerId), a) &&
                samePeer(exactPeer(saved.peers, b.peerId), b) && samePeer(b, input),
            "exact-ID update replaced another peer, duplicated B or mutated its input");
    require(saved.preferredPeerId == b.peerId && cli::loadPeerState(path).peerId == b.peerId,
            "exact-ID update lost preferred identity");
    require(cli::savePeerRecord(path, a), "nonselected exact-ID save failed");
    require(cli::loadPeerState(path).peerId == b.peerId, "nonselected save changed preferred peer");
    require(cli::savePeerRecord(path, a, true), "explicit preferred-ID selection failed");
    saved = cli::loadPeerStates(path);
    require(saved.preferredPeerId == a.peerId && saved.preferredPeerChannel == a.peerChannel &&
                cli::loadPeerState(path).peerId == a.peerId,
            "explicit selection did not persist the exact preferred ID");
}

void testRegistryRejectsConflictsWithoutMutation() {
    TempDirectory temp;
    const auto path = (temp.path / "peers.conf").string();
    const auto a = identifiedPeer("peer-A", 1, "127.0.0.2", "host-A");
    const auto b = identifiedPeer("peer-B", 2, "127.0.0.3", "host-B");
    const auto c = identifiedPeer("peer-C", 3, "127.0.0.4", "host-C");
    require(cli::savePeerRecord(path, a), "initial exact-ID save failed");
    require(cli::loadPeerStates(path).preferredPeerId == a.peerId, "first record was not preferred");
    const auto reject = [&](const cli::PersistedPeerState& candidate, const std::string& reason) {
        const auto before = readFile(path);
        const auto input = candidate;
        require(!cli::savePeerRecord(path, candidate, true), reason + " was accepted");
        require(readFile(path) == before && samePeer(candidate, input), reason + " changed persisted/input state");
    };
    // Test conflicts before reaching capacity so a capacity rejection cannot
    // accidentally conceal an unsafe channel/IP/hostname replacement.
    auto conflict = b;
    conflict.peerChannel = a.peerChannel;
    reject(conflict, "different-ID channel collision");
    conflict = b;
    conflict.peerAddress = a.peerAddress;
    reject(conflict, "different-ID IP collision");
    conflict = b;
    conflict.peerHostName = a.peerHostName;
    reject(conflict, "different-ID hostname collision");
    for (const auto& id : std::vector<std::string>{"", "bad.id", "bad/id", "bad\nid", std::string(65, 'x')}) {
        auto invalid = b;
        invalid.peerId = id;
        reject(invalid, "invalid peer ID");
    }
    require(cli::validPeerId("AZaz09-_") && cli::validPeerId(std::string(64, 'x')),
            "documented peer ID characters/length were rejected");
    auto invalid = b;
    invalid.valid = false;
    reject(invalid, "invalid peer flag");
    invalid = b;
    invalid.peerAddress = "not-an-ip";
    reject(invalid, "invalid peer address");
    invalid = b;
    invalid.peerChannel = 256;
    reject(invalid, "invalid peer channel");
    require(cli::savePeerRecord(path, b), "second exact-ID peer was rejected");
    reject(c, "third peer beyond capacity");
    // A matching ID must not allow an update to steal the other peer's key.
    conflict = a;
    conflict.peerAddress = b.peerAddress;
    reject(conflict, "existing-ID update colliding with another IP");
    conflict = a;
    conflict.peerChannel = b.peerChannel;
    reject(conflict, "existing-ID update colliding with another channel");
    conflict = a;
    conflict.peerHostName = b.peerHostName;
    reject(conflict, "existing-ID update colliding with another hostname");

    const auto duplicatePath = (temp.path / "duplicate.conf").string();
    auto duplicate = b;
    duplicate.peerId = a.peerId;
    std::ofstream(duplicatePath) << "peerCount=2\npreferredPeerId=peer-A\n"
                                << fixturePeer(a, "peer0.") << fixturePeer(duplicate, "peer1.");
    const auto beforeDuplicate = readFile(duplicatePath);
    require(cli::loadPeerStates(duplicatePath).peers.size() == 2,
            "loader hid duplicate IDs before registry validation");
    require(!cli::savePeerRecord(duplicatePath, a, true) && !cli::removePeerRecord(duplicatePath, a.peerId),
            "ambiguous duplicate-ID registry was mutated");
    require(readFile(duplicatePath) == beforeDuplicate, "duplicate-ID rejection changed the snapshot");
    const auto before = readFile(path);
    require(!cli::removePeerRecord(path, "missing") && !cli::removePeerRecord(path, "bad/id") &&
                !cli::savePeerRecord("", a) && readFile(path) == before,
            "invalid removal/path changed existing registry state");
}

void testScopedRemovalAndEmptyRegistryRestart() {
    TempDirectory temp;
    const auto path = (temp.path / "peers.conf").string();
    auto a = identifiedPeer("peer-A", 1, "127.0.0.2", "host-A");
    const auto b = identifiedPeer("peer-B", 2, "127.0.0.3", "host-B");
    require(cli::savePeerRecord(path, a) && cli::savePeerRecord(path, b), "two-peer setup failed");
    require(cli::removePeerRecord(path, b.peerId), "exact B removal failed");
    auto saved = cli::loadPeerStates(path);
    require(saved.peers.size() == 1 && samePeer(exactPeer(saved.peers, a.peerId), a) &&
                saved.removedPeers.size() == 1 && samePeer(exactPeer(saved.removedPeers, b.peerId), b),
            "removing B changed/tombstoned A or lost B's exact tombstone");
    require(saved.preferredPeerId == a.peerId && saved.preferredPeerChannel == a.peerChannel &&
                cli::loadPeerState(path).peerId == a.peerId, "removing nonpreferred B changed preferred A");
    const auto before = readFile(path);
    require(!cli::savePeerRecord(path, b, true) && !cli::removePeerRecord(path, b.peerId) &&
                readFile(path) == before, "removed B was resurrected or repeated removal changed state");
    a.settingsCounter = 555;
    require(cli::savePeerRecord(path, a), "B tombstone prevented unrelated A update");
    auto replacement = b;
    replacement.peerId = "replacement-B";
    require(cli::savePeerRecord(path, replacement), "exact B tombstone suppressed a distinct peer sharing B's mapping");
    saved = cli::loadPeerStates(path);
    require(saved.peers.size() == 2 && samePeer(exactPeer(saved.peers, a.peerId), a) &&
                saved.removedPeers.size() == 1 && samePeer(exactPeer(saved.removedPeers, b.peerId), b),
            "new peer/update damaged the scoped removal marker");

    const auto currentPath = (temp.path / "current.conf").string();
    require(cli::savePeerRecord(currentPath, a) && cli::savePeerRecord(currentPath, b, true),
            "preferred B setup failed");
    require(cli::removePeerRecord(currentPath, b.peerId), "preferred B removal failed");
    saved = cli::loadPeerStates(currentPath);
    require(saved.preferredPeerId == a.peerId && saved.preferredPeerChannel == a.peerChannel &&
                cli::loadPeerState(currentPath).peerId == a.peerId, "removing preferred B did not fall back to A");
    require(cli::removePeerRecord(currentPath, a.peerId), "last peer removal failed");
    saved = cli::loadPeerStates(currentPath);
    require(fs::exists(currentPath) && saved.peers.empty() && saved.removedPeers.size() == 2 &&
                saved.preferredPeerId.empty() && !saved.preferredPeerChannel && !cli::loadPeerState(currentPath).valid,
            "last removal lost tombstones, retained preference or resurrected a peer after restart");
    require(samePeer(exactPeer(saved.removedPeers, a.peerId), a) &&
                samePeer(exactPeer(saved.removedPeers, b.peerId), b), "last removal lost exact tombstone contents");

    // An explicit empty registry is authoritative even if stale legacy fields
    // remain in a migrated/previously written file. Do not adapt to legacy
    // fallback accidentally resurrecting the last removed peer.
    std::ofstream(currentPath, std::ios::app) << fixturePeer(a, "", false);
    const auto restarted = cli::loadPeerStates(currentPath);
    require(restarted.peers.empty() && restarted.removedPeers.size() == 2 &&
                !cli::loadPeerState(currentPath).valid, "peerCount=0 resurrected an unprefixed legacy ghost");
    require(cli::savePeerStates(currentPath, restarted), "empty tombstone registry rewrite failed");
    const auto final = cli::loadPeerStates(currentPath);
    require(final.peers.empty() && final.removedPeers.size() == 2,
            "empty registry/tombstones did not survive another load/save");
}

template <typename Action>
void requireFailedRegistryWrite(const fs::path& path, Action action) {
    const auto before = readFile(path);
    const auto entries = std::distance(fs::directory_iterator(path.parent_path()), fs::directory_iterator{});
    const auto child = fork();
    require(child >= 0, "registry writer fork failed");
    if (child == 0) {
        std::signal(SIGXFSZ, SIG_IGN);
        const rlimit limit{16, 16};
        if (setrlimit(RLIMIT_FSIZE, &limit) != 0)
            _exit(2);
        _exit(action() ? 1 : 0);
    }
    int status = 0;
    pid_t waited;
    do {
        waited = waitpid(child, &status, 0);
    } while (waited < 0 && errno == EINTR);
    require(waited == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
            "registry partial write did not fail cleanly");
    require(readFile(path) == before, "failed registry helper changed peers/preference/tombstones");
    require(std::distance(fs::directory_iterator(path.parent_path()), fs::directory_iterator{}) == entries,
            "failed registry write left a temporary file");
}

void testRegistryWriteFailurePreservesState() {
    TempDirectory temp;
    const auto path = temp.path / "peers.conf";
    const auto a = identifiedPeer("peer-A", 1, "127.0.0.2", "host-A");
    const auto b = identifiedPeer("peer-B", 2, "127.0.0.3", "host-B");
    require(cli::savePeerRecord(path.string(), a) && cli::savePeerRecord(path.string(), b, true),
            "failure test setup failed");
    auto update = a;
    update.settingsCounter = 999;
    requireFailedRegistryWrite(path, [&] { return cli::savePeerRecord(path.string(), update, true); });
    requireFailedRegistryWrite(path, [&] { return cli::removePeerRecord(path.string(), b.peerId); });
    const auto loaded = cli::loadPeerStates(path.string());
    require(loaded.peers.size() == 2 && loaded.removedPeers.empty() && loaded.preferredPeerId == b.peerId &&
                samePeer(exactPeer(loaded.peers, a.peerId), a) && samePeer(exactPeer(loaded.peers, b.peerId), b),
            "failed exact-ID update/removal changed restart state");
}
}  // namespace

int main() {
    try {
        testAtomicPeerSnapshots();
        testPeerChannelZero();
        testFullWidthCountersAndSparseIndexes();
        testLegacyIdentityMigration();
        testPreferredIdentityAndExactUpdates();
        testRegistryRejectsConflictsWithoutMutation();
        testRegistryWriteFailurePreservesState();
        testScopedRemovalAndEmptyRegistryRestart();
        std::cout << "peer snapshot persistence tests passed\n";
    } catch (const std::exception& error) {
        std::cerr << "peer snapshot persistence test failed: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
