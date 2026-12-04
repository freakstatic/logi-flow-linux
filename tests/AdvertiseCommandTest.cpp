#include "logi/flow/cli/AdvertiseCommand.hpp"

#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
namespace cli = logi::flow::cli;

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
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
}

int main() {
    try {
        parserCases();
    } catch (const std::exception& error) {
        std::cerr << "Advertise command test failed: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
