#include "logi/flow/cli/DeviceSettingsState.hpp"
#include "logi/flow/cli/PeerState.hpp"
#include "logi/flow/lib/FlowProtocol.hpp"

#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace {
namespace cli = logi::flow::cli;
namespace wire = logi::flow::lib;
namespace fs = std::filesystem;

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

struct TempDirectory {
    fs::path path;
    TempDirectory() {
        const auto base = fs::exists("/tmp/opencode") ? fs::path("/tmp/opencode") : fs::temp_directory_path();
        auto pattern = (base / "flow-device-settings-test-XXXXXX").string();
        require(mkdtemp(pattern.data()) != nullptr, "temporary directory failed");
        path = pattern;
    }
    ~TempDirectory() {
        std::error_code ignored;
        fs::remove_all(path, ignored);  // Only this test's unique directory.
    }
};

std::string readFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

cli::ConfiguredFlowDevice mouse(std::string uniq = "01:02:11:22:33:44") {
    return {.path = "/synthetic/mouse",
            .hidName = "offline fixture",
            .uniq = std::move(uniq),
            .vendorId = 0x046d,
            .productId = 0xb034,
            .lastKnownFlowChannel = {},
            .protocolDeviceId = {}};
}

wire::ProtocolIdentity identity(const cli::ConfiguredFlowDevice& device) {
    return {wire::makeDeviceIdentityFromUniq(device.uniq), {}};
}

wire::Bytes snapshot(const cli::ConfiguredFlowDevice& device, std::uint32_t revision) {
    auto protocol = wire::ProtocolContext::create(identity(device));
    require(static_cast<bool>(protocol), "fixture codec failed");
    wire::SettingsPacket settings;
    settings.localHostName = "local-fixture";
    settings.localChannel = 0;
    settings.peerHostName = "topology-name-not-authority";
    settings.peerChannel = 1;
    settings.counter = revision;
    settings.preferences = wire::SettingsPreferences{.layout = "vertical",
                                                     .on = false,
                                                     .ctrlKey = true,
                                                     .copyPaste = false,
                                                     .dragDrop = false,
                                                     .hotCorners = true,
                                                     .keyboardLink = false};
    auto result = protocol.value().settingsBody(settings);
    require(static_cast<bool>(result), "fixture Settings failed");
    return result.value();
}

void exactSnapshotAndDeviceIsolation() {
    TempDirectory temp;
    std::ostringstream err;
    const auto stateFile = (temp.path / "peer.conf").string();
    const auto first = mouse();
    // Same final four serial bytes and hence same legacy wire identity: these
    // physical mice still need distinct durable history.
    auto second = mouse("99:88:11:22:33:44");
    cli::DeviceSettingsState a(stateFile, first, identity(first), err);
    cli::DeviceSettingsState b(stateFile, second, identity(second), err);
    require(a.enabled() && b.enabled() && a.path() != b.path(), "full physical uniq was not used for the key");
    auto moved = first;
    moved.path = "/different/hidraw-path";
    require(cli::DeviceSettingsState::physicalKey(moved) == cli::DeviceSettingsState::physicalKey(first),
            "HID path affected physical key");
    moved.uniq = "01-02-11-22-33-44";
    require(cli::DeviceSettingsState::physicalKey(moved) == cli::DeviceSettingsState::physicalKey(first),
            "equivalent serial separators changed key");
    moved.productId++;
    require(cli::DeviceSettingsState::physicalKey(moved) != cli::DeviceSettingsState::physicalKey(first),
            "VID/PID namespace missing");
    require(b.update(snapshot(second, 9)), "second mouse save failed");
    for (const auto revision : {0U, 0x80000000U, std::numeric_limits<std::uint32_t>::max(), 7U}) {
        const auto body = snapshot(first, revision);
        require(a.update(body), "snapshot save failed");
        cli::DeviceSettingsState loaded(stateFile, first, identity(first), err);
        loaded.load();
        require(loaded.body() == body, "exact snapshot bytes/revision were not retained");
        const auto packet = wire::parseFarsPacketResult(loaded.body());
        const auto decoded = wire::ProtocolContext::create(identity(first)).value().settings(packet.value().payload);
        require(decoded && decoded.value().counter == revision && decoded.value().preferences.layout == "vertical" &&
                    !decoded.value().preferences.on && decoded.value().preferences.ctrlKey &&
                    !decoded.value().preferences.copyPaste && !decoded.value().preferences.dragDrop &&
                    decoded.value().preferences.hotCorners,
                "preferences/full uint32 revision changed");
        loaded.load();
        require(loaded.body() == body, "second startup load changed body");
    }
    b.load();
    require(b.body() == snapshot(second, 9), "first mouse update changed second mouse history");
    require((fs::status(a.path()).permissions() & fs::perms::all) == (fs::perms::owner_read | fs::perms::owner_write),
            "snapshot file is not mode 0600");
    require((fs::status(fs::path(a.path()).parent_path()).permissions() & fs::perms::all) == fs::perms::owner_all,
            "snapshot directory is not mode 0700");
}

void rejectDisabledAndInvalidSnapshots() {
    TempDirectory temp;
    std::ostringstream err;
    const auto stateFile = (temp.path / "peer.conf").string();
    const auto device = mouse();
    const auto good = snapshot(device, 15);
    for (const auto& uniq : {"", "fallback", "/dev/hidraw0", "01:02:03", "00:00:00:00", "ff:ff:ff:ff", "01:02:gg:04"}) {
        auto invalid = mouse(uniq);
        cli::DeviceSettingsState disabled(stateFile, invalid, identity(device), err);
        disabled.load();
        require(!disabled.enabled() && !disabled.update(good) && disabled.body().empty(),
                "unusable uniq received fallback snapshot history");
    }
    auto noNamespace = device;
    noNamespace.vendorId = 0;
    require(!cli::DeviceSettingsState::physicalKey(noNamespace), "missing VID accepted");
    noNamespace = device;
    noNamespace.productId = 0;
    require(!cli::DeviceSettingsState::physicalKey(noNamespace), "missing PID accepted");
    cli::DeviceSettingsState absent(stateFile, std::nullopt, identity(device), err);
    require(!absent.enabled() && absent.body().empty(), "absent device got fallback key");
    require(!fs::exists(stateFile + ".device-settings"), "disabled store created files");

    cli::DeviceSettingsState store(stateFile, device, identity(device), err);
    require(store.update(good), "initial snapshot failed");
    const auto original = readFile(store.path());
    const auto parsed = wire::parseFarsPacketResult(good);
    auto wrongIdentity = identity(device);
    wrongIdentity.device[0] ^= 1;
    wire::SettingsPacket settings;
    settings.localHostName = "another";
    settings.peerHostName = "peer-fixture";
    settings.peerChannel = 1;
    const auto wrongBody = wire::ProtocolContext::create(wrongIdentity).value().settingsBody(settings);
    require(static_cast<bool>(wrongBody), "wrong identity fixture failed");
    auto badSchema = parsed.value().payload;
    badSchema.resize(12);
    for (const auto& invalid : {wire::Bytes("not FARS"), wire::Bytes(20000, 'x'),
                                wire::makeFarsPacket("OtherPacket", 1, parsed.value().payload),
                                wire::makeFarsPacket("SettingsPacket", 2, parsed.value().payload), good + "trailing",
                                wire::makeFarsPacket("SettingsPacket", 1, badSchema), wrongBody.value()}) {
        require(!store.update(invalid) && store.body() == good && readFile(store.path()) == original,
                "invalid body changed accepted history");
        std::ofstream(store.path(), std::ios::binary)
            << "version=1\nkey=" << *cli::DeviceSettingsState::physicalKey(device)
            << "\nbodyhex=" << wire::bytesToHex(invalid) << '\n';
        cli::DeviceSettingsState loaded(stateFile, device, identity(device), err);
        loaded.load();
        require(loaded.body().empty(), "invalid on-disk body was accepted");
        std::ofstream(store.path(), std::ios::binary) << original;
    }
    for (const auto& text :
         {std::string("version=2\nkey=") + *cli::DeviceSettingsState::physicalKey(device) +
              "\nbodyhex=" + wire::bytesToHex(good) + '\n',
          std::string("version=1\nkey=wrong-device\nbodyhex=") + wire::bytesToHex(good) + '\n',
          std::string("version=1\nkey=") + *cli::DeviceSettingsState::physicalKey(device) + "\nbodyhex=zz\n",
          std::string(40000, 'x')}) {
        std::ofstream(store.path(), std::ios::binary) << text;
        cli::DeviceSettingsState loaded(stateFile, device, identity(device), err);
        loaded.load();
        require(loaded.body().empty(), "bad version/key/format/oversize file was accepted");
    }
    std::ofstream(store.path(), std::ios::binary) << original;
    cli::DeviceSettingsState wrongCodec(stateFile, device, wrongIdentity, err);
    wrongCodec.load();
    require(wrongCodec.body().empty(), "wrong configured protocol identity loaded cached Settings");
    require(!err.str().empty(), "rejection diagnostics missing");
}

void unsafeStorageIsRejected() {
    TempDirectory temp;
    std::ostringstream err;
    const auto device = mouse();
    const auto stateFile = (temp.path / "peer.conf").string();
    cli::DeviceSettingsState store(stateFile, device, identity(device), err);
    require(store.update(snapshot(device, 1)), "initial private snapshot failed");
    const auto original = readFile(store.path());
    fs::permissions(store.path(), fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read);
    cli::DeviceSettingsState unsafeFile(stateFile, device, identity(device), err);
    unsafeFile.load();
    require(unsafeFile.body().empty(), "nonprivate file was loaded");
    fs::permissions(store.path(), fs::perms::owner_read | fs::perms::owner_write);
    const auto directory = fs::path(store.path()).parent_path();
    fs::permissions(directory, fs::perms::owner_all | fs::perms::group_read);
    cli::DeviceSettingsState unsafeDirectory(stateFile, device, identity(device), err);
    unsafeDirectory.load();
    require(unsafeDirectory.body().empty() && !unsafeDirectory.update(snapshot(device, 2)) &&
                readFile(store.path()) == original,
            "nonprivate directory was used for snapshots");
    fs::permissions(directory, fs::perms::owner_all);
    const auto target = temp.path / "unrelated-private-file";
    fs::rename(store.path(), target);
    fs::create_symlink(target, store.path());
    cli::DeviceSettingsState symlink(stateFile, device, identity(device), err);
    symlink.load();
    require(symlink.body().empty(), "snapshot symlink was followed");
    require(symlink.update(snapshot(device, 3)) && readFile(target) == original,
            "atomic replacement followed a destination symlink");
}

void atomicFailureRetainsDiskAndMemory() {
    TempDirectory temp;
    std::ostringstream err;
    const auto device = mouse();
    const auto stateFile = (temp.path / "peer.conf").string();
    cli::DeviceSettingsState store(stateFile, device, identity(device), err);
    require(store.update(snapshot(device, 100)), "initial snapshot failed");
    const auto original = readFile(store.path());
    const auto newer = snapshot(device, 101);
    const auto child = fork();
    require(child >= 0, "fork failed");
    if (child == 0) {
        std::signal(SIGXFSZ, SIG_IGN);
        const rlimit limit{16, 16};
        if (setrlimit(RLIMIT_FSIZE, &limit) != 0)
            _exit(2);
        const bool saved = store.update(newer);
        store.load();  // A startup call cannot overwrite accepted in-memory history.
        _exit(!saved && store.body() == newer ? 0 : 1);
    }
    int status = 0;
    pid_t waited;
    do {
        waited = waitpid(child, &status, 0);
    } while (waited < 0 && errno == EINTR);
    require(waited == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
            "atomic write failure lost memory history or reported success");
    require(readFile(store.path()) == original, "partial save destroyed previous file");
    require(std::distance(fs::directory_iterator(fs::path(store.path()).parent_path()), fs::directory_iterator{}) == 1,
            "failed write leaked temporary file");
    require(store.update(newer), "save did not recover after failure");
    // Rename failure must also retain destination contents and latest memory.
    fs::remove(store.path());
    fs::create_directory(store.path());
    std::ofstream(fs::path(store.path()) / "marker") << "keep";
    const auto newest = snapshot(device, 102);
    require(!store.update(newest) && store.body() == newest && readFile(fs::path(store.path()) / "marker") == "keep",
            "failed rename changed destination or lost memory history");
}

void explicitUnpairResetsOnlyNamedPeerTopology() {
    TempDirectory temp;
    std::ostringstream err;
    const auto device = mouse();
    const auto stateFile = (temp.path / "peer.conf").string();
    auto protocol = wire::ProtocolContext::create(identity(device));
    cli::DeviceSettingsState store(stateFile, device, identity(device), err);
    for (const auto revision : {43U, 0x80000000U, std::numeric_limits<std::uint32_t>::max()}) {
        require(store.update(snapshot(device, revision)), "full topology save failed");
        require(store.clearPeerTopology("local-fixture", 0), "explicit unpair normalization failed");
        const auto body = store.body();
        const auto packet = wire::parseFarsPacketResult(body);
        const auto decoded = protocol.value().settings(packet.value().payload);
        require(decoded && decoded.value().counter == revision + 1U && decoded.value().senderChannel == 0 &&
                    !decoded.value().keyboardIdentity && decoded.value().preferences.layout == "horizontal" &&
                    decoded.value().preferences.on && !decoded.value().preferences.ctrlKey &&
                    decoded.value().preferences.copyPaste && decoded.value().preferences.dragDrop &&
                    !decoded.value().preferences.hotCorners && !decoded.value().preferences.keyboardLink,
                "explicit unpair did not advance exactly once/reset native defaults/unknown keyboard");
        int ownRows = 0;
        for (const auto& row : decoded.value().rows) {
            require(row.keyboardChannel == wire::unsetSettingsKeyboardChannel(), "unpair retained keyboard channel");
            require(row.hostName.empty() || (row.hostName == "local-fixture" && row.channel == 0),
                    "unpair retained a named nonlocal peer");
            ownRows += row.hostName == "local-fixture";
        }
        require(ownRows == 1, "unpair did not restore exactly one ownhost row");
        const auto disk = readFile(store.path());
        require(store.clearPeerTopology("local-fixture", 0) && store.body() == body && readFile(store.path()) == disk,
                "repeated explicit unpair advanced local-only history");
        cli::DeviceSettingsState loaded(stateFile, device, identity(device), err);
        loaded.load();
        require(loaded.body() == body && loaded.clearPeerTopology("local-fixture", 0) && loaded.body() == body,
                "local-only reset did not survive restart idempotently");
    }

    // Incoming active removal may preserve received preferences. The engine has
    // already normalized its snapshot before dispatcher finalization: leave the
    // complete accepted body alone rather than resetting/incrementing again.
    wire::SettingsPacket activeRemoval{
        .localHostName = "local-fixture",
        .localChannel = 0,
        .peerHostName = {},
        .counter = 99,
        .templateRows = {},
        .preferences = wire::SettingsPreferences{.layout = "vertical",
                                                 .on = false,
                                                 .ctrlKey = true,
                                                 .copyPaste = false,
                                                 .dragDrop = false,
                                                 .hotCorners = true,
                                                 .keyboardLink = false},
    };
    const auto normalized = protocol.value().settingsBody(activeRemoval);
    require(normalized && store.update(normalized.value()), "active normalized removal fixture failed");
    const auto before = readFile(store.path());
    require(store.clearPeerTopology("local-fixture", 0) && store.body() == normalized.value() &&
                readFile(store.path()) == before,
            "active removal was reset or incremented twice");
    cli::DeviceSettingsState absent(stateFile, std::nullopt, identity(device), err);
    require(absent.clearPeerTopology("local-fixture", 0) && absent.body().empty(), "disabled unpair was not a no-op");
    auto unknownMouse = device;
    unknownMouse.uniq.clear();
    cli::DeviceSettingsState unknown(stateFile, unknownMouse, identity(device), err);
    require(!unknown.enabled() && unknown.clearPeerTopology("local-fixture", 0) && unknown.body().empty(),
            "unknown physical identity unpair invented fallback history");
    cli::DeviceSettingsState empty((temp.path / "empty.conf").string(), device, identity(device), err);
    require(empty.clearPeerTopology("local-fixture", 0) && empty.body().empty() && !fs::exists(empty.path()),
            "unpair invented history without a prior snapshot");
    require(!fs::exists(stateFile) && !cli::loadPeerState(stateFile).valid,
            "offline device reset created peer authority");
}

void unpairSaveFailureRetainsLatestMemory() {
    TempDirectory temp;
    std::ostringstream err;
    const auto device = mouse();
    const auto stateFile = (temp.path / "peer.conf").string();
    cli::DeviceSettingsState store(stateFile, device, identity(device), err);
    require(store.update(snapshot(device, 70)), "full topology save failed");
    const auto original = readFile(store.path());
    const auto expected = wire::ProtocolContext::create(identity(device))
                              .value()
                              .settingsBody(wire::SettingsPacket{
                                  .localHostName = "local-fixture",
                                  .localChannel = 0,
                                  .peerHostName = {},
                                  .counter = 71,
                                  .templateRows = {},
                                  .preferences = wire::SettingsPreferences{},
                              });
    require(static_cast<bool>(expected), "normalized fixture failed");
    const auto child = fork();
    require(child >= 0, "unpair writer fork failed");
    if (child == 0) {
        std::signal(SIGXFSZ, SIG_IGN);
        const rlimit limit{16, 16};
        if (setrlimit(RLIMIT_FSIZE, &limit) != 0)
            _exit(2);
        const bool saved = store.clearPeerTopology("local-fixture", 0);
        const bool repeated = store.clearPeerTopology("local-fixture", 0);
        _exit(!saved && repeated && store.body() == expected.value() && !err.str().empty() ? 0 : 1);
    }
    int status = 0;
    pid_t waited;
    do {
        waited = waitpid(child, &status, 0);
    } while (waited < 0 && errno == EINTR);
    require(waited == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
            "unpair save failure lost memory normalization or repeated its increment");
    require(readFile(store.path()) == original, "failed offline unpair save destroyed previous disk snapshot");
    require(std::distance(fs::directory_iterator(fs::path(store.path()).parent_path()), fs::directory_iterator{}) == 1,
            "failed offline unpair save leaked temporary file");
}

void independentFromPeerAuthorityAndCustomInstances() {
    TempDirectory temp;
    std::ostringstream err;
    const auto device = mouse();
    const auto stateFile = (temp.path / "primary.conf").string();
    const auto customFile = (temp.path / "custom.conf").string();
    cli::DeviceSettingsState first(stateFile, device, identity(device), err);
    cli::DeviceSettingsState custom(customFile, device, identity(device), err);
    require(first.update(snapshot(device, 200)), "local snapshot failed");
    custom.load();
    require(custom.body().empty() && custom.path() != first.path(), "custom state path shared cache");
    require(!fs::exists(stateFile) && !fs::exists(stateFile + ".last") && !cli::loadPeerState(stateFile).valid,
            "topology snapshot resurrected peer files or pairing");
    cli::PersistedPeerState peer;
    peer.valid = true;
    peer.confirmed = false;
    peer.peerAddress = "127.0.0.2";
    peer.peerHostName = "topology-name-not-authority";
    peer.peerChannel = 1;
    peer.settingsCounter = 0;
    require(cli::savePeerState(stateFile, peer), "offline peer fixture save failed");
    const auto originalPeer = readFile(stateFile);
    require(first.update(snapshot(device, 201)) && readFile(stateFile) == originalPeer &&
                !cli::loadPeerState(stateFile).confirmed && cli::loadPeerState(stateFile).settingsCounter == 0,
            "cache changed peer confirmation or noSettings fallback counter");
    require(cli::removePeerState(stateFile, peer), "offline unpair fixture failed");
    cli::DeviceSettingsState afterUnpair(stateFile, device, identity(device), err);
    afterUnpair.load();
    require(afterUnpair.body() == snapshot(device, 201) && !cli::loadPeerState(stateFile).valid,
            "unpair removed history or history resurrected peer");
    require(custom.update(snapshot(device, 3)), "custom instance save failed");
    cli::DeviceSettingsState reloaded(stateFile, device, identity(device), err);
    reloaded.load();
    require(reloaded.body() == afterUnpair.body(), "custom instance overwrote primary history");

    const auto blocked = (temp.path / "blocked-primary.conf").string();
    fs::create_directory(blocked);
    std::ofstream(fs::path(blocked) / "marker") << "keep";
    peer.confirmed = true;
    require(!cli::savePeerState(blocked, peer), "primary peer failure fixture did not fail");
    cli::DeviceSettingsState independent(blocked, device, identity(device), err);
    require(independent.update(snapshot(device, 202)) && !cli::loadPeerState(blocked).valid &&
                readFile(fs::path(blocked) / "marker") == "keep",
            "cache success substituted for failed primary peer confirmation");
}
}  // namespace

int main() {
    try {
        exactSnapshotAndDeviceIsolation();
        rejectDisabledAndInvalidSnapshots();
        unsafeStorageIsRejected();
        atomicFailureRetainsDiskAndMemory();
        explicitUnpairResetsOnlyNamedPeerTopology();
        unpairSaveFailureRetainsLatestMemory();
        independentFromPeerAuthorityAndCustomInstances();
        std::cout << "device Settings snapshot persistence tests passed\n";
    } catch (const std::exception& error) {
        std::cerr << "device Settings snapshot test failed: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
