#include "logi/flow/cli/CliServeConfig.hpp"
#include "logi/flow/cli/SessionRuntimeConfig.hpp"

#include <iostream>
#include <stdexcept>
#include <type_traits>

namespace {
namespace cli = logi::flow::cli;

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

void startupValues() {
    for (int flags = 0; flags < 8; ++flags) {
        for (int channel : {0, 1, 2, 255}) {
            cli::ServeConfig parsed;
            parsed.localChannel = channel;
            parsed.runForever = flags & 1;
            parsed.manualAdvertise = flags & 2;
            parsed.noReconnect = flags & 4;
            parsed.localHostName = "runtime-fixture";
            parsed.stateFile = "/synthetic/primary";
            parsed.lastPeerFile = "/synthetic/diagnostic";
            parsed.removeGuardFile = "/synthetic/removal-guard";
            parsed.bootstrapKeyIdHex = "00017f80feff";
            parsed.bootstrapKeyHex = "fffe807f0100";
            const auto config = cli::makeSessionRuntimeConfig(parsed);
            require(config.localChannel == channel && config.runForever == parsed.runForever &&
                        config.manualAdvertise == parsed.manualAdvertise && config.noReconnect == parsed.noReconnect,
                    "startup flags or zero-based channel changed");
            require(config.localHostName == parsed.localHostName && config.stateFile == parsed.stateFile &&
                        config.lastPeerFile == parsed.lastPeerFile && config.removeGuardFile == parsed.removeGuardFile,
                    "startup identity or state paths changed");
            require(config.bootstrapKeyId == cli::Bytes("\x00\x01\x7f\x80\xfe\xff", 6) &&
                        config.bootstrapKey == cli::Bytes("\xff\xfe\x80\x7f\x01\x00", 6),
                    "bootstrap hex decoding changed");
        }
    }
}

void nativeTimingDefaults() {
    const cli::SessionRuntimeConfig defaults;
    const auto config = cli::makeSessionRuntimeConfig(cli::ServeConfig{});
    for (const auto* value : {&defaults, &config}) {
        require(value->outboundTcpConnectMs == 3000 && value->flowSocketReadMs == 1000 &&
                    value->initiateFlowRetryMs == 75 && value->outboundHandshakeTimeoutMs == 15000 &&
                    value->outboundUdpPollMs == 10 && value->pairAfterRemoveTimeoutMs == 30000,
                "session timing defaults changed");
        require(value->localChannel == 0 && !value->runForever && !value->manualAdvertise && !value->noReconnect,
                "startup configuration defaults changed");
        require(value->bootstrapKeyId.empty() && value->bootstrapKey.empty(), "absent bootstrap bytes were invented");
    }
}

void owningSnapshot() {
    const auto config = [] {
        cli::ServeConfig parsed;
        parsed.localHostName = "original";
        parsed.stateFile = "primary";
        parsed.lastPeerFile = "mirror";
        parsed.removeGuardFile = "guard";
        parsed.localChannel = 2;
        parsed.bootstrapKeyHex = "1234";
        parsed.bootstrapKeyIdHex = "5678";
        auto snapshot = cli::makeSessionRuntimeConfig(parsed);
        parsed.localHostName = "replacement";
        parsed.stateFile.clear();
        parsed.lastPeerFile.clear();
        parsed.removeGuardFile.clear();
        parsed.localChannel = 0;
        parsed.bootstrapKeyHex.clear();
        parsed.bootstrapKeyIdHex.clear();
        return snapshot;
    }();
    require(config.localHostName == "original" && config.stateFile == "primary" && config.lastPeerFile == "mirror" &&
                config.removeGuardFile == "guard" && config.localChannel == 2 &&
                config.bootstrapKey == cli::Bytes("\x12\x34", 2) && config.bootstrapKeyId == cli::Bytes("\x56\x78", 2),
            "startup snapshot borrowed parser storage");
}

}  // namespace

int main() {
    static_assert(!std::is_reference_v<decltype(cli::SessionRuntimeConfig::localChannel)>);
    static_assert(!std::is_reference_v<decltype(cli::SessionRuntimeConfig::bootstrapKey)>);
    try {
        startupValues();
        nativeTimingDefaults();
        owningSnapshot();
    } catch (const std::exception& error) {
        std::cerr << "Session runtime config test failed: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
