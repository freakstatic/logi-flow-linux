#include "logi/flow/cli/RuntimeDeviceSettings.hpp"

#include <iostream>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace {
namespace cli = logi::flow::cli;
namespace wire = logi::flow::lib;

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

cli::DaemonSettings keyboard(std::optional<int> channel = 0) {
    cli::DaemonSettings settings;
    settings.keyboardDevice = cli::ConfiguredFlowDevice{
        .path = "/synthetic/keyboard", .hidName = "fixture", .uniq = "01-02-03-04", .lastKnownFlowChannel = channel};
    return settings;
}

struct Fixture {
    cli::DaemonSettings loaded;
    std::optional<int> probe;
    std::vector<cli::DaemonSettings> saved;
    int probes = 0;
    int loads = 0;
    bool saveOk = true;
    std::ostringstream out, err;
    cli::RuntimeDeviceSettings runtime;

    explicit Fixture(cli::DaemonSettings initial = {}, std::optional<int> observed = std::nullopt)
        : loaded(initial),
          probe(observed),
          runtime(std::move(initial),
                  {
                      .load =
                          [&] {
                              ++loads;
                              return loaded;
                          },
                      .save =
                          [&](const cli::DaemonSettings& settings) {
                              saved.push_back(settings);
                              return saveOk;
                          },
                      .probeKeyboardChannel =
                          [&](const cli::DaemonSettings&) {
                              ++probes;
                              return probe;
                          },
                  },
                  out, err) {}
    ~Fixture() { wire::setConfiguredKeyboardIdentity({}); }
};

void startupAndReload() {
    Fixture empty;
    wire::setConfiguredKeyboardIdentity(wire::Bytes(8, 'x'));
    empty.runtime.initialize();
    require(empty.probes == 0 && empty.runtime.keyboardLinkTail().empty() &&
                empty.runtime.keyboardChannel() == wire::unsetSettingsKeyboardChannel() &&
                wire::configuredKeyboardIdentity().empty(),
            "empty startup retained keyboard metadata");

    for (const auto observed : {std::optional<int>{}, std::optional(-1), std::optional(0), std::optional(1),
                                std::optional(2), std::optional(3), std::optional(4)}) {
        Fixture fixture(keyboard(1), observed);
        fixture.runtime.initialize();
        const auto expected = observed && *observed >= 0 && *observed <= 3 ? *observed : 1;
        require(fixture.probes == 1 && fixture.runtime.keyboardChannel() == static_cast<unsigned>(expected) &&
                    fixture.saved.size() == static_cast<std::size_t>(expected != 1),
                "startup keyboard probe bounds or persistence changed");
        const auto& settings = fixture.runtime.settings();
        const auto& channel = fixture.runtime.keyboardChannel();
        const auto& tail = fixture.runtime.keyboardLinkTail();
        fixture.loaded = keyboard(2);
        require(fixture.runtime.reload() == "ok keyboard-link enabled\n" && fixture.probes == 1 && fixture.loads == 1 &&
                    &settings == &fixture.runtime.settings() && channel == 2 &&
                    tail == wire::makeKeyboardLinkTail("01-02-03-04", "keyboard", 84),
                "reload probed hardware or invalidated live metadata references");
        fixture.loaded = {};
        require(fixture.runtime.reload() == "ok keyboard-link disabled\n" &&
                    channel == wire::unsetSettingsKeyboardChannel() && tail.empty() &&
                    fixture.runtime.keyboardSerialIdentity().empty(),
                "disable retained keyboard metadata");
    }
    for (const auto invalid : {std::optional<int>{}, std::optional(-1), std::optional(4)}) {
        auto settings = keyboard(invalid);
        settings.keyboardDevice->uniq.clear();
        Fixture fixture(settings);
        fixture.runtime.initialize();
        require(
            fixture.runtime.keyboardChannel() == wire::unsetSettingsKeyboardChannel() &&
                fixture.runtime.keyboardLinkTail() == wire::makeKeyboardLinkTail("/synthetic/keyboard", "keyboard", 84),
            "unknown channel or path-based link identity changed");
    }
}

void identityLearningAndSaveFailure() {
    Fixture fixture(keyboard());
    fixture.runtime.initialize();
    const auto identity = wire::hexToBytes("0012345601020304");
    fixture.runtime.observeKeyboardIdentity(wire::hexToBytes("0012345604030201"));
    fixture.runtime.observeKeyboardIdentity("malformed");
    require(fixture.saved.empty() && wire::configuredKeyboardIdentity().empty(), "unmatched keyboard identity learned");
    fixture.runtime.observeKeyboardIdentity(identity);
    require(fixture.saved.size() == 1 && fixture.runtime.settings().keyboardDevice->protocolDeviceId == 0x123456 &&
                wire::configuredKeyboardIdentity() == identity,
            "matching serial did not learn native identity");
    fixture.runtime.observeKeyboardIdentity(identity);
    require(fixture.saved.size() == 1, "unchanged keyboard identity was persisted again");
    fixture.loaded = fixture.saved.back();
    static_cast<void>(fixture.runtime.reload());
    require(wire::configuredKeyboardIdentity() == identity, "reload discarded cached verified identity");
    fixture.saveOk = false;
    const auto replacement = wire::hexToBytes("0065432101020304");
    fixture.runtime.observeKeyboardIdentity(replacement);
    require(wire::configuredKeyboardIdentity() == replacement &&
                fixture.runtime.settings().keyboardDevice->protocolDeviceId == 0x654321 &&
                fixture.err.str().find("could not persist verified keyboard protocol identity") != std::string::npos,
            "failed persistence discarded the accepted runtime identity or diagnostic");
    Fixture startup(keyboard(), 2);
    startup.saveOk = false;
    startup.runtime.initialize();
    require(startup.runtime.keyboardChannel() == 2 &&
                startup.err.str().find("could not persist observed local keyboard host index") != std::string::npos,
            "startup save failure lost observed channel");
}
}  // namespace

int main() {
    try {
        startupAndReload();
        identityLearningAndSaveFailure();
    } catch (const std::exception& error) {
        std::cerr << "Runtime device settings test failed: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
