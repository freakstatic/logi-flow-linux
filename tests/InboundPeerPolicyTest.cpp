#include "logi/flow/cli/InboundPeerPolicy.hpp"

#include <unistd.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace {
namespace cli = logi::flow::cli;
namespace fs = std::filesystem;
using namespace std::chrono_literals;
const std::string kAddress = "192.0.2.10";
const std::string kOtherAddress = "192.0.2.20";

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

struct Fixture {
    cli::SessionRuntimeConfig config;
    std::string requestedPeer;
    cli::PeerConnectionState connection;
    cli::PersistedPeerState peer;
    cli::AdvertisingState advertising;
    std::ostringstream output;
    cli::PersistedPeersState saved;
    int loads = 0;
    std::function<void()> onLoad;
    cli::InboundPeerPolicy policy;

    Fixture()
        : policy{
              .config = config,
              .peerAddress = requestedPeer,
              .connection = connection,
              .peer = peer,
              .advertising = advertising,
              .daemonStart = cli::Clock::now() - 1h,
              .out = output,
              .loadSavedPeers =
                  [&](const std::string& path) {
                      require(path == config.stateFile, "admission loaded the wrong peer snapshot");
                      ++loads;
                      if (onLoad)
                          onLoad();
                      return saved;
                  },
          } {
        config.manualAdvertise = true;
        config.stateFile = "/synthetic/peers";
        peer.peerAddress = kOtherAddress;
        peer.confirmed = false;
        peer.enabled = false;
        connection.pendingOutboundPeer = "192.0.2.30";
        connection.queuedSavedPeerOutbound = true;
        connection.lastSavedPeerOutboundMs = 4567;
    }

    void expect(cli::InboundAdmission result, const std::string& address = kAddress) {
        output.str({});
        output.clear();
        require(policy.evaluate(address) == result, "unexpected inbound admission decision");
        const std::string expected =
            result == cli::InboundAdmission::RejectedRemovalGuard
                ? "rejected inbound Flow connection from " + address +
                      " during remove-from-flow guard; explicit pairing is required\n"
            : result == cli::InboundAdmission::RejectedUnknownPeer
                ? "rejected unknown inbound Flow peer " + address + "; explicit pairing is required\n"
                : "";
        require(output.str() == expected, "rejection diagnostic text or priority changed");
    }
};

void admissionMatrix() {
    // Guard, advertising, explicit-pair flag, manual mode, current peer validity,
    // current endpoint match, saved endpoint match, and two independent address
    // restrictions. A known peer intentionally bypasses pairing restrictions.
    for (int flags = 0; flags < 128; ++flags) {
        for (int startupRestriction = 0; startupRestriction < 3; ++startupRestriction) {
            for (int directedRestriction = 0; directedRestriction < 3; ++directedRestriction) {
                Fixture f;
                const bool guard = flags & 1;
                const bool advertising = flags & 2;
                const bool explicitPair = flags & 4;
                const bool manual = flags & 8;
                const bool valid = flags & 16;
                const bool currentMatch = flags & 32;
                const bool savedMatch = flags & 64;
                f.advertising.pairAfterRemoveDiscoveryOnlyUntilMs = guard ? cli::AdvertisingState::kForever : 0;
                f.advertising.untilMs = advertising ? cli::AdvertisingState::kForever : 0;
                f.advertising.pairAdvertise = explicitPair;
                f.config.manualAdvertise = manual;
                f.peer.valid = valid;
                f.peer.peerAddress = currentMatch ? kAddress : kOtherAddress;
                f.requestedPeer = startupRestriction == 0 ? "" : startupRestriction == 1 ? kAddress : kOtherAddress;
                f.connection.advertisePeerAddress = directedRestriction == 0   ? ""
                                                    : directedRestriction == 1 ? kAddress
                                                                               : kOtherAddress;
                cli::PersistedPeerState nonmatching;
                nonmatching.peerAddress = kOtherAddress;
                f.saved.peers.push_back(nonmatching);
                if (savedMatch) {
                    cli::PersistedPeerState matching;
                    // Preserve address-only lookup of persisted entries: no new
                    // confirmation, validity or enabled filter at this boundary.
                    matching.peerAddress = kAddress;
                    matching.confirmed = false;
                    matching.enabled = false;
                    f.saved.peers.push_back(matching);
                }
                const bool blocked = guard && !(advertising && explicitPair);
                const bool currentKnown = valid && currentMatch;
                const bool known = currentKnown || savedMatch;
                const bool pairing = advertising && (explicitPair || (!manual && !valid));
                const bool restricted = startupRestriction == 2 || directedRestriction == 2;
                const auto expected = blocked                             ? cli::InboundAdmission::RejectedRemovalGuard
                                      : known || (pairing && !restricted) ? cli::InboundAdmission::Accepted
                                                                          : cli::InboundAdmission::RejectedUnknownPeer;
                f.expect(expected);
                require(f.loads == (!blocked && !currentKnown ? 1 : 0),
                        "saved lookup was cached, skipped or performed before guard/current-peer checks");
                require(f.connection.pendingOutboundPeer == "192.0.2.30" && f.connection.queuedSavedPeerOutbound &&
                            f.connection.lastSavedPeerOutboundMs == 4567 && !f.connection.reconnectEnabled &&
                            !f.connection.savedPeerPresenceEnabled && !f.connection.savedPeerReconnectEnabled &&
                            f.advertising.pairAdvertise == explicitPair &&
                            f.advertising.untilMs == (advertising ? cli::AdvertisingState::kForever : 0) &&
                            f.advertising.pairAfterRemoveDiscoveryOnlyUntilMs ==
                                (guard ? cli::AdvertisingState::kForever : 0),
                        "admission changed reconnect, advertising or removal state");
            }
        }
    }
}

void liveStateAndLazyLookup() {
    Fixture f;
    f.expect(cli::InboundAdmission::RejectedUnknownPeer);
    cli::PersistedPeerState saved;
    saved.peerAddress = kAddress;
    f.saved.peers.push_back(saved);
    f.expect(cli::InboundAdmission::Accepted);
    f.saved.peers.clear();
    f.expect(cli::InboundAdmission::RejectedUnknownPeer);
    require(f.loads == 3, "persisted endpoints were cached across admissions");
    f.peer.valid = true;
    f.peer.peerAddress = kAddress;
    f.onLoad = [] { throw std::runtime_error("known current peer must not load persisted peers"); };
    f.expect(cli::InboundAdmission::Accepted);
    require(f.loads == 3, "current live peer match did not bypass persistence");
    f.advertising.pairAfterRemoveDiscoveryOnlyUntilMs = cli::AdvertisingState::kForever;
    f.expect(cli::InboundAdmission::RejectedRemovalGuard);
    require(f.loads == 3, "removal guard did not win over a known current peer");

    Fixture window;
    window.advertising.pairAdvertise = true;
    window.advertising.untilMs = cli::AdvertisingState::kForever;
    window.expect(cli::InboundAdmission::Accepted);
    window.advertising.untilMs = 1;  // Expired even though the explicit flag is set.
    window.expect(cli::InboundAdmission::RejectedUnknownPeer);
    window.advertising.pairAfterRemoveDiscoveryOnlyUntilMs = 1;  // Expired in-memory guard.
    window.peer.valid = true;
    window.peer.peerAddress = kAddress;
    window.expect(cli::InboundAdmission::Accepted);
}

void lookupPrecedesPairingAndRestrictionChecks() {
    Fixture f;
    f.config.manualAdvertise = false;
    f.advertising.untilMs = cli::AdvertisingState::kForever;
    // Model live state changing during the injected lookup. The old loop read
    // pairing/restriction state after loading; do not snapshot it earlier.
    f.onLoad = [&] { f.connection.advertisePeerAddress = kOtherAddress; };
    f.expect(cli::InboundAdmission::RejectedUnknownPeer);
    f.onLoad = [&] { f.connection.advertisePeerAddress.clear(); };
    f.expect(cli::InboundAdmission::Accepted);
    f.onLoad = [&] { f.peer.valid = true; };
    f.expect(cli::InboundAdmission::RejectedUnknownPeer);
    f.onLoad = [&] { f.advertising.pairAdvertise = true; };
    f.expect(cli::InboundAdmission::Accepted);
    require(f.loads == 4, "unknown endpoint lookup count changed");
}

struct TempGuard {
    std::string path;
    TempGuard() {
        const auto base = fs::exists("/tmp/opencode") ? fs::path("/tmp/opencode") : fs::temp_directory_path();
        auto pattern = (base / "flow-inbound-guard-XXXXXX").string();
        const int fd = mkstemp(pattern.data());
        require(fd >= 0, "temporary guard creation failed");
        path = pattern;
        close(fd);
    }
    ~TempGuard() {
        std::error_code ignored;
        fs::remove(path, ignored);  // Only this test's unique guard file.
    }
};

void persistentRemovalGuard() {
    TempGuard guard;
    Fixture f;
    f.config.removeGuardFile = guard.path;
    f.config.manualAdvertise = false;
    f.advertising.untilMs = cli::AdvertisingState::kForever;
    f.peer.valid = true;
    f.peer.peerAddress = kAddress;
    f.expect(cli::InboundAdmission::RejectedRemovalGuard);
    require(f.loads == 0 && fs::exists(guard.path), "persistent guard was cleared or ignored for a known endpoint");
    f.advertising.pairAdvertise = true;
    f.expect(cli::InboundAdmission::Accepted);
    require(fs::exists(guard.path), "explicit pairing admission removed the persistent guard");
    f.advertising.pairAdvertise = false;
    require(fs::remove(guard.path), "test guard removal failed");
    f.expect(cli::InboundAdmission::Accepted);
    f.peer.valid = false;
    f.advertising.untilMs = 0;
    f.expect(cli::InboundAdmission::RejectedUnknownPeer);
    require(f.loads == 1, "missing guard prevented ordinary saved-peer lookup");
}
}  // namespace

int main() {
    try {
        admissionMatrix();
        liveStateAndLazyLookup();
        lookupPrecedesPairingAndRestrictionChecks();
        persistentRemovalGuard();
    } catch (const std::exception& error) {
        std::cerr << "Inbound peer policy test failed: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
