#include "logi/flow/cli/AdvertiseCommand.hpp"
#include "logi/flow/cli/CliCommon.hpp"

#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <tuple>
#include <utility>
#include <vector>

namespace {
namespace cli = logi::flow::cli;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

bool samePeer(const cli::PersistedPeerState& a, const cli::PersistedPeerState& b) {
    return std::tie(a.valid, a.confirmed, a.peerAddress, a.peerHostName, a.localHostName, a.localChannel, a.peerChannel,
                    a.settingsCounter, a.enabled) == std::tie(b.valid, b.confirmed, b.peerAddress, b.peerHostName,
                                                              b.localHostName, b.localChannel, b.peerChannel,
                                                              b.settingsCounter, b.enabled);
}

void parserCases() {
    struct Case {
        cli::Args tokens;
        int duration;
        const char* error;
    };
    const std::vector<Case> cases{
        {{"advertise"}, 30000, ""},
        {{"advertise", "seconds=1.2349"}, 1234, ""},
        {{"advertise", "seconds", "0.001"}, 1, ""},
        {{"advertise", "ms=600000"}, 600000, ""},
        {{"advertise", "seconds=600"}, 600000, ""},
        {{"advertise", "seconds=+2"}, 2000, ""},
        {{"advertise", "seconds=0x1p1"}, 2000, ""},
        {{"advertise", "ms=", "seconds=2"}, 2000, ""},
        {{"advertise", "ms=10", "seconds=nan"}, 10, ""},
        {{"advertise", "ms=5", "ms=10"}, 5, ""},
        {{"advertise", "peer=::", "ignored"}, 30000, ""},
        {{"advertise", "peer=0.0.0.0"}, 30000, ""},
        {{"advertise", "seconds=nan"}, 0, "duration"},
        {{"advertise", "seconds=inf"}, 0, "duration"},
        {{"advertise", "seconds=1e308"}, 0, "duration"},
        {{"advertise", "seconds=600.001"}, 0, "duration"},
        {{"advertise", "seconds=0.0001"}, 0, "duration"},
        {{"advertise", "seconds=-1"}, 0, "duration"},
        {{"advertise", "ms=0"}, 0, "duration"},
        {{"advertise", "ms=600001"}, 0, "duration"},
        {{"advertise", "ms=2147483648"}, 0, "duration"},
        {{"advertise", "ms=+1"}, 0, "duration"},
        {{"advertise", "ms=bad", "seconds=2"}, 0, "duration"},
        {{"advertise", "peer=hostname"}, 0, "peer address"},
        {{"advertise", "peer=hostname", "ms=bad"}, 0, "peer address"},
    };
    for (const auto& c : cases) {
        cli::Bytes error = "stale error";
        const auto parsed = cli::parseAdvertiseRequest(c.tokens, &error);
        const std::string expected = std::string(c.error).empty() ? ""
                                     : std::string(c.error) == "duration"
                                         ? "error invalid advertise duration; use seconds/ms up to 600s\n"
                                         : "error invalid advertise peer address\n";
        require(error == expected && parsed.has_value() == expected.empty(),
                "advertise parse outcome/diagnostic changed");
        if (parsed)
            require(parsed->durationMs == c.duration && parsed->mode == cli::AdvertiseMode::Start,
                    "duration grammar, conversion, precedence or defaults changed");
        require(cli::parseAdvertiseRequest(c.tokens, nullptr).has_value() == expected.empty(),
                "null error output changed parsing");
    }
    for (const auto* alias : {"after-remove", "post-remove"}) {
        const auto request = cli::parseAdvertiseRequest({"advertise", "pair", alias, "peer", "192.0.2.2"}, nullptr);
        require(request && request->forcePair && request->postRemove && request->peerAddress == "192.0.2.2",
                "pairing flags, aliases or peer token grammar changed");
    }
    cli::Bytes error;
    const auto stop = cli::parseAdvertiseRequest({"advertise", "peer=bad", "ms=bad", "pair", "stop"}, &error);
    require(stop && stop->mode == cli::AdvertiseMode::Stop && error.empty(), "stop no longer bypasses validation");
}

struct Fixture {
    cli::PersistedPeerState peer;
    cli::AdvertisingState ad;
    cli::PeerConnectionState connection;
    const cli::Clock::time_point start = cli::Clock::now() - 1h;
    int channel = 0;
    std::string guard, primary = "/synthetic/peers", mirror = "/synthetic/peers.last";
    std::string startupPeer = "192.0.2.3", broadcast = "192.0.2.255";
    bool noReconnect = false;
    bool primaryOk = true, mirrorOk = true;
    std::ostringstream output;
    std::vector<std::string> events;
    std::vector<cli::PersistedPeerState> removedPeers;
    std::function<void()> onRemove, onSend;
    cli::AdvertiseCommandPolicy policy;

    Fixture()
        : policy{
              .peerState = peer,
              .adState = ad,
              .connection = connection,
              .daemonStart = start,
              .localChannel = channel,
              .removeGuardFile = guard,
              .stateFile = primary,
              .lastPeerFile = mirror,
              .peerAddress = startupPeer,
              .broadcastAddress = broadcast,
              .noReconnect = noReconnect,
              .out = output,
              .removeStateFile =
                  [&](const std::string& path) {
                      require(!ad.pairOutboundAttempted && ad.pingedBeaconSources.empty() &&
                                  ad.pairAfterRemoveDiscoveryOnlyUntilMs == 0,
                              "file removal ran before common advertising/guard updates");
                      events.push_back("remove:" + path);
                      removedPeers.push_back(peer);
                      if (onRemove)
                          onRemove();
                      return path == primary ? primaryOk : mirrorOk;
                  },
              .sendPresence =
                  [&](const std::string& address) {
                      events.push_back("send:" + address);
                      if (onSend)
                          onSend();
                  },
          } {
        peer.valid = true;
        peer.confirmed = false;
        peer.enabled = false;
        peer.localHostName = "linux-fixture";
        peer.peerHostName = "windows-fixture";
        peer.peerAddress = "192.0.2.2";
        peer.localChannel = 2;
        peer.peerChannel = 1;
        peer.settingsCounter = 17;
        ad.untilMs = cli::AdvertisingState::kForever;
        ad.pairAdvertise = ad.pairAdvertiseAfterRemove = ad.pairOutboundAttempted = true;
        ad.pairAdvertiseDiscoveryOnlyUntilMs = 99;
        ad.pingedBeaconSources = {"192.0.2.9"};
        connection.advertisePeerAddress = "192.0.2.8";
        connection.lastSavedPeerOutboundMs = 4567;
        connection.postRemovePairingSessionActive = true;
    }
};

std::string normalizeRemaining(cli::Bytes reply, int duration) {
    const std::string key = "advertiseRemainingMs=";
    const auto offset = reply.find(key);
    require(offset != std::string::npos, "advertise reply omitted remaining time");
    const auto end = reply.find_first_of(" \n", offset + key.size());
    const auto value = reply.substr(offset + key.size(), end - offset - key.size());
    const auto remaining = cli::parseInt(value);
    require(remaining && *remaining >= 0 && *remaining <= duration, "remaining time escaped requested duration");
    reply.replace(offset + key.size(), value.size(), "#");
    return reply;
}

void startMatrix() {
    for (int options = 0; options < 256; ++options) {
        for (int gates = 0; gates < 8; ++gates) {
            Fixture f;
            f.peer.valid = options & 1;
            f.noReconnect = options & 2;
            cli::AdvertiseRequest request;
            request.forcePair = options & 4;
            request.postRemove = options & 8;
            if (options & 16)
                request.peerAddress = "192.0.2.4";
            if (!(options & 32))
                f.startupPeer.clear();
            if (options & 64)
                f.connection.pendingOutboundPeer = "192.0.2.5";
            if (options & 128)
                f.peer.peerAddress.clear();
            f.connection.reconnectEnabled = gates & 1;
            f.connection.savedPeerPresenceEnabled = gates & 2;
            f.connection.savedPeerReconnectEnabled = gates & 4;
            f.connection.queuedSavedPeerOutbound = gates & 2;
            const auto beforePeer = f.peer;
            const auto beforeConnection = f.connection;
            const auto began = cli::elapsedMs(f.start);
            const auto reply = normalizeRemaining(f.policy.apply(request), request.durationMs);
            const auto ended = cli::elapsedMs(f.start);
            const bool forced = request.forcePair || request.postRemove || (beforePeer.valid && f.noReconnect);
            const bool saved = beforePeer.valid && !forced;
            const auto pairingTarget = request.peerAddress.empty() ? f.startupPeer : request.peerAddress;
            std::vector<std::string> expectedEvents;
            std::string expectedLog;
            if (forced) {
                expectedEvents = {"remove:" + f.primary, "remove:" + f.mirror};
                require(f.removedPeers.size() == 2 && samePeer(f.removedPeers[0], beforePeer) &&
                            samePeer(f.removedPeers[1], beforePeer),
                        "forced pairing did not delete both snapshots before reset");
                cli::PersistedPeerState reset;
                reset.localHostName = beforePeer.localHostName;
                reset.localChannel = static_cast<std::uint32_t>(f.channel);
                require(samePeer(f.peer, reset),
                        "forced pairing changed the local reset identity or retained remote metadata");
                if (beforePeer.valid)
                    expectedLog = std::string(request.forcePair ? "forcing" : "starting") +
                                  " pairing advertise; clearing saved peer windows-fixture@" + beforePeer.peerAddress +
                                  "\n";
                if (request.postRemove && pairingTarget.empty())
                    expectedLog +=
                        "pairing advertise is using post-remove handshake mode from control flag\n"
                        "pairing advertise after remove will briefly prefer InitiateDiscovery before beacon fallback\n";
            } else {
                require(samePeer(f.peer, beforePeer) && f.removedPeers.empty(),
                        "ordinary advertise removed or reset peer metadata");
            }
            const bool queueSaved =
                saved && !beforePeer.peerAddress.empty() && beforeConnection.pendingOutboundPeer.empty();
            if (queueSaved)
                expectedLog += "queued saved-peer reconnect to " + beforePeer.peerAddress + " after advertise\n";
            if (!f.startupPeer.empty())
                expectedEvents.push_back("send:" + f.startupPeer);
            if (!saved && !request.peerAddress.empty())
                expectedEvents.push_back("send:" + request.peerAddress);
            expectedEvents.push_back("send:" + f.broadcast);
            require(f.events == expectedEvents && f.output.str() == expectedLog,
                    "advertise effect order or diagnostics changed");
            require(f.connection.reconnectEnabled == (saved && beforeConnection.reconnectEnabled) &&
                        f.connection.savedPeerPresenceEnabled == saved &&
                        f.connection.savedPeerReconnectEnabled == saved,
                    "advertise merged or incorrectly restored reconnect gates");
            const auto target =
                saved ? (queueSaved ? beforePeer.peerAddress : beforeConnection.pendingOutboundPeer) : pairingTarget;
            require(f.connection.pendingOutboundPeer == target &&
                        f.connection.advertisePeerAddress == (saved ? "" : request.peerAddress) &&
                        f.connection.queuedSavedPeerOutbound ==
                            (saved && (queueSaved || beforeConnection.queuedSavedPeerOutbound)),
                    "advertise overwrote pending saved work or retained stale pairing work");
            require(f.ad.untilMs >= began + request.durationMs && f.ad.untilMs <= ended + request.durationMs &&
                        !f.ad.pairOutboundAttempted && f.ad.pingedBeaconSources.empty() &&
                        f.ad.pairAdvertise == !saved && f.ad.pairAdvertiseAfterRemove == request.postRemove &&
                        f.connection.lastSavedPeerOutboundMs == 4567 && f.connection.postRemovePairingSessionActive,
                    "advertise changed window, unrelated timestamps or pairing flags");
            if (request.postRemove && pairingTarget.empty())
                require(f.ad.pairAdvertiseDiscoveryOnlyUntilMs >= std::min(f.ad.untilMs, began + 3000) &&
                            f.ad.pairAdvertiseDiscoveryOnlyUntilMs <= std::min(f.ad.untilMs, ended + 3000),
                        "post-remove discovery preference deadline changed");
            else
                require(f.ad.pairAdvertiseDiscoveryOnlyUntilMs == 0,
                        "ordinary advertise retained post-remove preference");
            const auto peerSuffix = request.peerAddress.empty() ? "\n" : " peer=" + request.peerAddress + "\n";
            const auto expectedReply =
                forced ? "ok advertising=1 pairing=1 forcePair=" + std::string(request.forcePair ? "1" : "0") +
                             " postRemove=" + std::string(request.postRemove ? "1" : "0") + " advertiseRemainingMs=#" +
                             peerSuffix
                : saved ? "ok advertising=1 pairing=0 presence=1 reconnect=1 advertiseRemainingMs=# peer=" +
                              beforePeer.peerAddress + "\n"
                        : "ok advertising=1 pairing=1 postRemove=0 advertiseRemainingMs=#" + peerSuffix;
            require(reply == expectedReply, "advertise success reply shape changed");
        }
    }
}

void stopAndEffectFailures() {
    for (int gates = 0; gates < 8; ++gates) {
        Fixture f;
        f.connection.reconnectEnabled = gates & 1;
        f.connection.savedPeerPresenceEnabled = gates & 2;
        f.connection.savedPeerReconnectEnabled = gates & 4;
        f.ad.pairAfterRemoveDiscoveryOnlyUntilMs = cli::AdvertisingState::kForever;
        f.ad.loggedPairAfterRemoveWait = true;
        const auto before = f.peer;
        const auto reply = f.policy.apply({.mode = cli::AdvertiseMode::Stop});
        require(reply == "ok advertising=0 pairing=0 advertiseRemainingMs=0\n" && samePeer(f.peer, before) &&
                    f.events.empty() && f.output.str().empty() && f.ad.untilMs == 0 && !f.ad.pairAdvertise &&
                    !f.ad.pairAdvertiseAfterRemove && !f.ad.pairOutboundAttempted &&
                    f.ad.pairAdvertiseDiscoveryOnlyUntilMs == 0 && f.ad.pingedBeaconSources.empty() &&
                    f.connection.savedPeerPresenceEnabled == f.connection.reconnectEnabled &&
                    f.connection.savedPeerReconnectEnabled == f.connection.reconnectEnabled &&
                    f.connection.pendingOutboundPeer.empty() && f.connection.advertisePeerAddress.empty() &&
                    !f.connection.queuedSavedPeerOutbound && f.ad.loggedPairAfterRemoveWait &&
                    f.ad.pairAfterRemoveDiscoveryOnlyUntilMs == cli::AdvertisingState::kForever,
                "stop changed peer/removal state, sent effects or restored the wrong gates");
    }
    for (int failures = 0; failures < 4; ++failures) {
        Fixture f;
        f.primaryOk = !(failures & 1);
        f.mirrorOk = !(failures & 2);
        const auto reply = f.policy.apply({.forcePair = true});
        require(reply.starts_with("ok ") && !f.peer.valid && f.events.size() == 4,
                "file deletion failure prevented pairing reset or presence effects");
        const auto expected =
            std::string("forcing pairing advertise; clearing saved peer windows-fixture@192.0.2.2\n") +
            (f.primaryOk ? "" : "warning: failed to remove peer state /synthetic/peers\n") +
            (f.mirrorOk ? "" : "warning: failed to remove last-peer state /synthetic/peers.last\n");
        require(f.output.str() == expected, "independent primary/mirror failure diagnostics changed");
    }
    Fixture expired;
    expired.onRemove = [&] { expired.ad.untilMs = 0; };
    require(expired.policy.apply({.forcePair = true}).find("advertiseRemainingMs=0") != std::string::npos &&
                expired.events == std::vector<std::string>{"remove:/synthetic/peers", "remove:/synthetic/peers.last"},
            "expired window still sent presence after file effects");
    Fixture duplicate;
    duplicate.onSend = [&] { duplicate.ad.untilMs = 0; };
    const auto duplicateReply = duplicate.policy.apply({.peerAddress = duplicate.startupPeer, .forcePair = true});
    require(duplicateReply.find("advertiseRemainingMs=0") != std::string::npos &&
                duplicate.events == std::vector<std::string>{"remove:/synthetic/peers", "remove:/synthetic/peers.last",
                                                             "send:192.0.2.3", "send:192.0.2.3", "send:192.0.2.255"},
            "presence was deduplicated, reordered or rechecked between sends");
}

void guardFileLifecycle() {
    const auto base = fs::exists("/tmp/opencode") ? fs::path("/tmp/opencode") : fs::temp_directory_path();
    auto pattern = (base / "flow-advertise-guard-XXXXXX").string();
    const int fd = mkstemp(pattern.data());
    require(fd >= 0, "temporary guard creation failed");
    close(fd);
    struct GuardCleanup {
        std::string path;
        ~GuardCleanup() {
            std::error_code ignored;
            fs::remove(path, ignored);
        }
    } cleanup{pattern};
    Fixture f;
    f.startupPeer.clear();  // Exercise the discovery-only, untargeted removal path.
    f.guard = pattern;
    f.ad.pairAfterRemoveDiscoveryOnlyUntilMs = cli::AdvertisingState::kForever;
    f.ad.loggedPairAfterRemoveWait = true;
    static_cast<void>(f.policy.apply({.mode = cli::AdvertiseMode::Stop}));
    require(fs::exists(pattern), "stop deleted the persistent removal guard");
    f.onRemove = [&] { require(!fs::exists(pattern), "peer deletion preceded removal guard clearing"); };
    static_cast<void>(f.policy.apply({.durationMs = 1000, .postRemove = true}));
    require(!fs::exists(pattern) && !f.ad.loggedPairAfterRemoveWait && f.ad.pairAfterRemoveDiscoveryOnlyUntilMs == 0 &&
                f.ad.pairAdvertiseDiscoveryOnlyUntilMs == f.ad.untilMs &&
                f.output.str().starts_with("cleared remove-from-flow pending guard for explicit advertise\n"),
            "explicit advertise did not clear the guard first or clamp its shorter preference window");
}

void connectWithConfiguredPeer() {
    Fixture f;
    f.peer = {};
    f.connection = {};
    const auto request = cli::parseAdvertiseRequest({"advertise", "ms", "30000"}, nullptr);
    require(request && !request->forcePair, "ordinary Connect unexpectedly forces pairing");
    static_cast<void>(f.policy.apply(*request));
    require(f.ad.pairAdvertise && f.connection.pendingOutboundPeer == f.startupPeer &&
                !f.connection.queuedSavedPeerOutbound && f.removedPeers.empty(),
            "Connect only advertised without queuing the configured pairing target");
    Fixture saved;
    saved.connection = {};
    const auto before = saved.peer;
    static_cast<void>(saved.policy.apply(*request));
    require(samePeer(saved.peer, before) && saved.removedPeers.empty() && !saved.ad.pairAdvertise &&
                saved.connection.pendingOutboundPeer == before.peerAddress && saved.connection.queuedSavedPeerOutbound,
            "Connect reset saved pairing instead of reconnecting the saved peer");
}
}  // namespace

int main() {
    try {
        parserCases();
        startMatrix();
        stopAndEffectFailures();
        guardFileLifecycle();
        connectWithConfiguredPeer();
    } catch (const std::exception& error) {
        std::cerr << "Advertise command test failed: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
