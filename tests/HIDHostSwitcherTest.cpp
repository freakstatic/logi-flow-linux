#include "logi/flow/cli/HIDHostSwitcher.hpp"
#include "logi/flow/cli/HidSwitch.hpp"

#include <chrono>
#include <condition_variable>
#include <iostream>
#include <set>
#include <sstream>
#include <stdexcept>

namespace {
using namespace std::chrono_literals;
struct Call {
    std::string path;
    unsigned target;
    std::thread::id thread;
    logi::flow::cli::HidppDiscoveryCache* cache;
};
std::mutex mutex;
std::condition_variable ready;
std::vector<Call> calls;
bool block = false, entered = false;
bool probeBlock = false, probeEntered = false;
std::optional<int> probeHost;
std::size_t probes = 0;

void require(bool value, const char* message) {
    if (!value)
        throw std::runtime_error(message);
}
void awaitCalls(std::size_t count) {
    std::unique_lock lock(mutex);
    require(ready.wait_for(lock, 3s, [&] { return calls.size() >= count; }), "HID worker timed out");
    require(calls.size() == count, "unexpected extra HID call");
}
void unblock() {
    {
        std::lock_guard lock(mutex);
        block = false;
        probeBlock = false;
    }
    ready.notify_all();
}

struct ReleaseOnFailure {
    ~ReleaseOnFailure() { unblock(); }
};

std::size_t callCount() {
    std::lock_guard lock(mutex);
    return calls.size();
}

void expectNoCalls(std::size_t count) {
    std::unique_lock lock(mutex);
    require(!ready.wait_for(lock, 50ms, [&] { return calls.size() != count; }),
            "suppressed/canceled peer issued a HID call");
}

void gateNextCall() {
    std::lock_guard lock(mutex);
    block = true;
    entered = false;
}

void awaitGate() {
    std::unique_lock lock(mutex);
    require(ready.wait_for(lock, 3s, [] { return entered; }), "worker did not enter peer gate");
}

void testPeerSwitches() {
    namespace cli = logi::flow::cli;
    cli::PersistedPeerState legacy;
    legacy.valid = true;
    legacy.localChannel = 3;
    legacy.peerChannel = 3;
    cli::DaemonSettings settings;
    settings.flowDevice.emplace();
    settings.flowDevice->path = "/test/shared-mouse";
    settings.keyboardDevice.emplace();
    settings.keyboardDevice->path = "/test/shared-keyboard";
    settings.keyboardDevice->lastKnownFlowChannel = 3;
    std::ostringstream log;
    cli::HIDHostSwitcher switcher(legacy, settings, log, 1, 60000);
    ReleaseOnFailure releaseOnFailure;
    switcher.setPeerKeyboardChannel(1);
    const cli::HidPeerTarget a{"A", 1, 0, 1, 2, 0};
    const cli::HidPeerTarget b{"B", 7, 0, 2, 0, 3};
    const auto first = callCount();
    auto before = first;
    for (const cli::HidSwitchPolicy policy :
         {cli::HidSwitchPolicy{.enabled = false}, cli::HidSwitchPolicy{.dryRun = true}}) {
        switcher.switchForPeer(a, 1, "A-suppressed-idle", true, policy);
        expectNoCalls(before);
    }
    switcher.switchForPeer(a, 1, "A", true);
    awaitCalls(before + 2);
    require(calls[before].target == 0 && calls[before + 1].target == 1,
            "peer A lost keyboard zero or used legacy mouse mapping");
    switcher.switchForPeer(b, 2, "B", true);
    awaitCalls(before + 4);
    require(calls[before + 2].target == 3 && calls[before + 3].target == 2,
            "peer B used peer A keyboard/mouse mapping");
    switcher.switchForPeer(b, 2, "B-return", false);
    awaitCalls(before + 6);
    require(calls[before + 4].target == 0 && calls[before + 5].target == 0,
            "peer B return lost local keyboard zero or used legacy local mapping");
    switcher.switchForPeer(a, 99, "A-unrelated-channel", false);
    awaitCalls(before + 8);
    require(calls[before + 6].target == 2 && calls[before + 7].target == 3,
            "peer API changed unrelated-channel clamp or local keyboard mapping");
    switcher.switchForPeer(a, 1, "A-return", false);
    awaitCalls(before + 10);
    require(calls[before + 8].target == 2 && calls[before + 9].target == 0,
            "peer A return read the legacy or peer B local mapping");

    // B replaces A globally while A's keyboard is in flight. Closing A,
    // A's late ACK and A's no-HID/dry-run commands must leave B pending.
    before = callCount();
    gateNextCall();
    switcher.switchForPeer(a, 1, "A-blocked", true);
    awaitGate();
    auto mutableB = b;
    switcher.switchForPeer(mutableB, 2, "B-snapshot", true);
    mutableB.peerId = "changed";
    mutableB.connection = 99;
    mutableB.peerChannel = 1;
    mutableB.peerKeyboardChannel = 1;
    switcher.cancelPeerSwitches(a.peerId, a.connection);
    switcher.resetPeerDedupState(a.peerId, a.connection);
    for (const cli::HidSwitchPolicy policy :
         {cli::HidSwitchPolicy{.enabled = false}, cli::HidSwitchPolicy{.dryRun = true}})
        switcher.switchForPeer(a, 1, "A-suppressed", true, policy);
    switcher.switchForPeer(b, 2, "B-duplicate", true);
    unblock();
    awaitCalls(before + 3);
    require(calls[before].target == 0 && calls[before + 1].target == 3 && calls[before + 2].target == 2,
            "closing A canceled B, leaked A's mouse operation or changed B's snapshot");
    expectNoCalls(before + 3);

    // Scope both ACK reset and cancellation by connection as well as peer ID.
    // A B dispatch to the same mouse host with a different keyboard is not a
    // duplicate; neither is a reconnect with a new connection token.
    switcher.resetPeerDedupState("B", 6);
    switcher.switchForPeer(b, 2, "B-old-ACK", true);
    expectNoCalls(before + 3);
    switcher.resetPeerDedupState("B", 7);
    switcher.switchForPeer(b, 2, "B-current-ACK", true);
    awaitCalls(before + 5);
    auto changedKeyboard = b;
    changedKeyboard.peerKeyboardChannel = 0;
    switcher.switchForPeer(changedKeyboard, 2, "B-keyboard-update", true);
    awaitCalls(before + 7);
    require(calls[before + 5].target == 0 && calls[before + 6].target == 2,
            "dedup ignored a changed keyboard destination");
    auto reconnectedB = b;
    reconnectedB.connection = 8;
    reconnectedB.peerKeyboardChannel = 0;
    switcher.switchForPeer(reconnectedB, 2, "B-reconnected", true);
    awaitCalls(before + 9);

    before = callCount();
    switcher.resetPeerDedupState("B", 8);
    gateNextCall();
    switcher.switchForPeer(reconnectedB, 2, "B-active", true);
    awaitGate();
    switcher.cancelPeerSwitches("A", 1);
    switcher.cancelPeerSwitches("B", 7);
    switcher.resetPeerDedupState("A", 1);
    switcher.switchForPeer(reconnectedB, 2, "B-still-duplicate", true);
    unblock();
    awaitCalls(before + 2);
    expectNoCalls(before + 2);
    require(calls[before + 1].target == 2, "closing A or old B canceled active B's mouse half");

    // Matching cancellation stops the not-yet-issued mouse half. Its already
    // started keyboard operation remains bounded by the existing device timeout.
    before = callCount();
    switcher.resetPeerDedupState("B", 8);
    gateNextCall();
    switcher.switchForPeer(reconnectedB, 2, "B-canceled", true);
    awaitGate();
    switcher.cancelPeerSwitches("B", 8);
    switcher.switchForPeer(a, 1, "A-after-B", true);
    unblock();
    awaitCalls(before + 3);
    require(calls[before + 1].target == 0 && calls[before + 2].target == 1,
            "matching peer cancellation retained B's mouse operation");

    // A burst retains only the newest physical job, not a per-peer backlog.
    before = callCount();
    switcher.resetPeerDedupState("A", 1);
    gateNextCall();
    switcher.switchForPeer(a, 1, "burst-active", true);
    awaitGate();
    for (int i = 0; i < 200; ++i)
        switcher.switchForPeer(i % 2 ? b : a, i % 2 ? 2 : 1, "burst-pending", true);
    switcher.cancelPeerSwitches("A", 1);
    unblock();
    awaitCalls(before + 3);
    expectNoCalls(before + 3);
    require(calls[before + 1].target == 3 && calls[before + 2].target == 2,
            "physical worker retained a peer backlog instead of the latest B job");

    // Service-off still cancels all peers, including pending and active work.
    before = callCount();
    switcher.resetPeerDedupState("B", 7);
    gateNextCall();
    switcher.switchForPeer(b, 2, "B-before-off", true);
    awaitGate();
    switcher.switchForPeer(a, 1, "A-before-off", true);
    switcher.setEnabled(false);
    switcher.switchForPeer(b, 2, "B-while-off", true);
    unblock();
    expectNoCalls(before + 1);
    switcher.setEnabled(true);
    switcher.switchForPeer(a, 1, "A-after-on", true);
    awaitCalls(before + 3);

    // Peer ID matters even with equal connection tokens and destinations.
    auto sameDestinationB = b;
    sameDestinationB.connection = a.connection;
    sameDestinationB.peerChannel = a.peerChannel;
    sameDestinationB.peerKeyboardChannel = a.peerKeyboardChannel;
    switcher.switchForPeer(sameDestinationB, 1, "B-same-destination", true);
    awaitCalls(before + 5);
    switcher.resetPeerDedupState("A", 1);
    switcher.switchForPeer(sameDestinationB, 1, "B-same-destination-duplicate", true);
    expectNoCalls(before + 5);
    const cli::HidPeerTarget unknownKeyboard{"unknown-keyboard", 9, 0, 2};
    switcher.switchForPeer(unknownKeyboard, 2, "unknown-keyboard", true);
    awaitCalls(before + 6);
    require(calls.back().path == "/test/shared-mouse" && calls.back().target == 2,
            "unknown keyboard mapping was guessed from another peer or the mouse");
    switcher.joinPendingThreads();
    require(log.str().find("B-duplicate SetCurrentHost targetFlowChannel=2 -> hidHostValue=2 "
                           "easySwitchChannel=2 skipped duplicate") != std::string::npos,
            "A's ACK reset B's duplicate suppression");
    std::set<std::thread::id> workers;
    // This switcher has one worker for both origins, even during replacements.
    for (std::size_t i = first; i < calls.size(); ++i)
        workers.insert(calls[i].thread);
    require(workers.size() == 1, "two-peer switching spawned more than one physical worker");
}

void testOwnershipProbe(bool staleConfiguration, bool staleRevision, std::optional<int> host) {
    namespace cli = logi::flow::cli;
    cli::PersistedPeerState legacy;
    cli::DaemonSettings settings;
    settings.flowDevice.emplace();
    settings.flowDevice->path = "/test/probe-mouse";
    std::ostringstream log;
    cli::HIDHostSwitcher switcher(legacy, settings, log, 1, 0);
    ReleaseOnFailure releaseOnFailure;
    cli::FlowOwnership ownership;
    std::size_t before;
    {
        std::lock_guard lock(mutex);
        probeBlock = true;
        probeEntered = false;
        probeHost = host;
        before = probes;
    }
    switcher.pollOwnership(ownership, 0, log);
    {
        std::unique_lock lock(mutex);
        require(ready.wait_for(lock, 3s, [] { return probeEntered; }), "ownership probe did not start");
    }
    for (int i = 0; i < 20; ++i)
        switcher.pollOwnership(ownership, 0, log);
    {
        std::lock_guard lock(mutex);
        require(probes == before + 1, "ownership polling duplicated the physical probe");
    }
    if (staleConfiguration)
        switcher.cancelPendingSwitches();
    if (staleRevision)
        ownership.beginSession();
    unblock();
    const auto deadline = cli::Clock::now() + 3s;
    do {
        switcher.pollOwnership(ownership, 0, log);
        require(cli::Clock::now() < deadline, "ownership probe completion timed out");
        std::this_thread::yield();
    } while (switcher.ownershipPollMs() == 50);
    if (staleConfiguration || staleRevision || !host) {
        require(!ownership.localMouse().has_value() && !ownership.pendingLocalClaim(),
                "stale/unknown physical observation became an ownership claim");
    } else {
        require(ownership.localMouse() == (host == 0) && ownership.pendingLocalClaim() == (host == 0),
                "ownership did not reflect the confirmed physical local/nonlocal observation");
        require(!ownership.known(), "physical nonlocal observation invented a named remote owner");
    }
    switcher.joinPendingThreads();
}
}  // namespace

namespace logi::flow::cli {
// These stubs cannot enumerate, open, probe or switch any host device.
std::vector<HidRawDeviceInfo> enumerateHidrawDevices() {
    return {};
}
std::optional<HidRawDeviceInfo> resolveConfiguredFlowDevice(const DaemonSettings&) {
    return {};
}
std::optional<HidRawDeviceInfo> resolveConfiguredKeyboardDevice(const DaemonSettings&) {
    return {};
}
bool looksLikePointerDevice(const HidRawDeviceInfo&) {
    return true;
}
std::optional<int> inferFlowChannelFromHidDevice(const std::string&, int, std::ostream*, std::string*,
                                                 HidppDiscoveryCache*) {
    std::unique_lock lock(mutex);
    ++probes;
    probeEntered = true;
    ready.notify_all();
    ready.wait(lock, [] { return !probeBlock; });
    return probeHost;
}
HidSwitchResult switchDiscoveredHidToHostIndex(std::uint32_t target, std::optional<int>, int, bool,
                                               std::ostream* diagnostics, const std::string& path,
                                               HidppDiscoveryCache* cache) {
    std::unique_lock lock(mutex);
    calls.push_back({path, target, std::this_thread::get_id(), cache});
    entered = true;
    ready.notify_all();
    ready.wait(lock, [] { return !block; });
    if (diagnostics)
        *diagnostics << "stage=current-host observedCurrentHost=unknown\n";
    return {true, "stage=change-host result=no-reply-unconfirmed destinationConfirmed=0"};
}
}  // namespace logi::flow::cli

int main() {
    namespace cli = logi::flow::cli;
    try {
        cli::PersistedPeerState peer;
        peer.valid = true;
        peer.localChannel = 0;
        peer.peerChannel = 1;
        cli::DaemonSettings settings;
        settings.flowDevice.emplace();
        settings.flowDevice->path = "/test/mouse";
        settings.keyboardDevice.emplace();
        settings.keyboardDevice->path = "/test/keyboard";
        settings.keyboardDevice->lastKnownFlowChannel = 2;
        std::ostringstream log;
        cli::HIDHostSwitcher switcher(peer, settings, log, 1, 0);
        ReleaseOnFailure releaseOnFailure;
        switcher.setPeerKeyboardChannel(0);  // Explicit raw keyboard zero, mouse peer slot one.
        switcher.switchLocalHidToFlowChannel(1, "peer", true);
        awaitCalls(2);
        require(calls[0].path == "/test/keyboard" && calls[0].target == 0 && calls[1].target == 1,
                "outbound keyboard used the mouse destination or dropped index zero");
        switcher.switchLocalHidToFlowChannel(1, "local", false);
        awaitCalls(4);
        require(calls[2].target == 2 && calls[3].target == 0, "return did not use per-device local indices");
        require(calls[0].cache && calls[1].cache && calls[0].cache != calls[1].cache &&
                    calls[0].cache == calls[2].cache && calls[1].cache == calls[3].cache,
                "worker did not retain separate keyboard/mouse discovery caches across handoffs");

        for (const cli::HidSwitchPolicy policy :
             {cli::HidSwitchPolicy{.enabled = false}, cli::HidSwitchPolicy{.dryRun = true}}) {
            switcher.switchLocalHidToFlowChannel(1, "suppressed", true, policy);
            std::unique_lock lock(mutex);
            require(!ready.wait_for(lock, 50ms, [] { return calls.size() != 4; }),
                    "no-hid/dry-run performed a hardware operation");
        }

        // One worker for arbitrarily many completed switches; no per-crossing
        // joinable thread or backlog is retained.
        for (std::size_t i = 0; i < 200; ++i) {
            switcher.switchLocalHidToFlowChannel(1, "repeat", false);
            awaitCalls(4 + (i + 1) * 2);
        }
        std::set<std::thread::id> workers;
        for (const auto& call : calls)
            workers.insert(call.thread);
        require(workers.size() == 1, "HID switches spawned new per-crossing workers");
        const auto before = calls.size();
        {
            std::lock_guard lock(mutex);
            block = true;
            entered = false;
        }
        switcher.switchLocalHidToFlowChannel(1, "old-departure", true);
        {
            std::unique_lock lock(mutex);
            require(ready.wait_for(lock, 3s, [] { return entered; }), "worker did not enter gate");
        }
        switcher.switchLocalHidToFlowChannel(1, "queued-departure", true);
        // A replacement/removal invalidates queued work and the not-yet-issued
        // mouse half of the in-flight job. Only its already-started call survives.
        settings.keyboardDevice.reset();
        settings.flowDevice->path = "/test/replacement-mouse";
        switcher.refreshDeviceSettings();
        switcher.switchLocalHidToFlowChannel(1, "return", false);
        unblock();
        awaitCalls(before + 2);
        switcher.joinPendingThreads();
        require(calls.back().path == "/test/replacement-mouse" && calls.back().target == 0,
                "removed keyboard/stale mouse path survived reconfiguration");
        require(calls[before].path == "/test/keyboard" && calls[before + 1].path != "/test/keyboard",
                "stale departure or removed keyboard ran after cancellation");
        require(log.str().find("device=keyboard path=/test/keyboard") != std::string::npos &&
                    log.str().find("observedCurrentHost=unknown") != std::string::npos &&
                    log.str().find("result=no-reply-unconfirmed destinationConfirmed=0") != std::string::npos,
                "worker discarded per-device diagnostics or implied destination confirmation");
        require(log.str().find("durationMs=") != std::string::npos, "per-device HID latency diagnostic missing");

        const auto beforeUnavailable = calls.size();
        settings.keyboardDevice.emplace();
        settings.keyboardDevice->path = "/test/missing-keyboard";
        settings.keyboardDevice->uniq = "unavailable-identity";
        settings.keyboardDevice->lastKnownFlowChannel = 0;
        std::ostringstream unavailableLog;
        cli::HIDHostSwitcher unavailable(peer, settings, unavailableLog, 1, 0);
        unavailable.switchLocalHidToFlowChannel(1, "return", false);
        awaitCalls(beforeUnavailable + 1);
        unavailable.joinPendingThreads();
        require(unavailableLog.str().find("device=keyboard path=/test/missing-keyboard stage=device-resolution "
                                          "result=device-unavailable") != std::string::npos,
                "missing configured keyboard was silently skipped");
        testPeerSwitches();
        testOwnershipProbe(false, false, 0);
        testOwnershipProbe(false, false, 2);
        testOwnershipProbe(false, false, std::nullopt);
        testOwnershipProbe(true, false, 0);
        testOwnershipProbe(false, true, 0);
    } catch (const std::exception& error) {
        unblock();
        std::cerr << "HID worker regression: " << error.what() << '\n';
        return 1;
    }
}
