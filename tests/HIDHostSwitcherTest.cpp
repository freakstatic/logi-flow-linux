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

void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void awaitCalls(std::size_t count) {
    std::unique_lock lock(mutex);
    require(ready.wait_for(lock, 3s, [&] { return calls.size() >= count; }), "HID worker timed out");
    require(calls.size() == count, "unexpected extra HID call");
}
void unblock() {
    { std::lock_guard lock(mutex); block = false; }
    ready.notify_all();
}
}

namespace logi::flow::cli {
// These stubs cannot enumerate, open, probe or switch any host device.
std::vector<HidRawDeviceInfo> enumerateHidrawDevices() { return {}; }
std::optional<HidRawDeviceInfo> resolveConfiguredFlowDevice(const DaemonSettings&) { return {}; }
std::optional<HidRawDeviceInfo> resolveConfiguredKeyboardDevice(const DaemonSettings&) { return {}; }
bool looksLikePointerDevice(const HidRawDeviceInfo&) { return true; }
std::optional<int> inferFlowChannelFromHidDevice(const std::string&, int, std::ostream*, std::string*,
                                              HidppDiscoveryCache*) { return {}; }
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
}

int main() {
    namespace cli = logi::flow::cli;
    try {
        cli::PersistedPeerState peer;
        peer.valid = true; peer.localChannel = 0; peer.peerChannel = 1;
        cli::DaemonSettings settings;
        settings.flowDevice.emplace(); settings.flowDevice->path = "/test/mouse";
        settings.keyboardDevice.emplace(); settings.keyboardDevice->path = "/test/keyboard";
        settings.keyboardDevice->lastKnownFlowChannel = 2;
        std::ostringstream log;
        cli::HIDHostSwitcher switcher(peer, settings, log, 1, 0);
        struct ReleaseOnFailure { ~ReleaseOnFailure() { unblock(); } } releaseOnFailure;
        switcher.setPeerKeyboardChannel(0); // Explicit raw keyboard zero, mouse peer slot one.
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

        for (const cli::HidSwitchPolicy policy : {cli::HidSwitchPolicy{.enabled = false},
                                                  cli::HidSwitchPolicy{.dryRun = true}}) {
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
        for (const auto& call : calls) workers.insert(call.thread);
        require(workers.size() == 1, "HID switches spawned new per-crossing workers");
        const auto before = calls.size();
        {
            std::lock_guard lock(mutex);
            block = true; entered = false;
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
    } catch (const std::exception& error) {
        unblock();
        std::cerr << "HID worker regression: " << error.what() << '\n';
        return 1;
    }
}
