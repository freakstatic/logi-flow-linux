#pragma once

#include "logi/flow/cli/AdvertisingState.hpp"
#include "logi/flow/cli/CliTypes.hpp"

#include <cstdint>
#include <string>

namespace logi::flow::cli {

struct ServeConfig;

// Fixed startup values shared by inbound and outbound session runners. Keep
// reloadable keyboard metadata and reconnect/advertising state outside this
// snapshot: their updates must remain visible to an already-running session.
struct SessionRuntimeConfig {
    int localChannel = 0;
    bool runForever = false;
    bool manualAdvertise = false;
    bool noReconnect = false;
    std::string localHostName;
    std::string stateFile;
    std::string lastPeerFile;
    std::string removeGuardFile;
    Bytes bootstrapKeyId;
    Bytes bootstrapKey;

    std::int64_t outboundTcpConnectMs = 3000;
    std::int64_t flowSocketReadMs = 1000;
    std::int64_t initiateFlowRetryMs = 75;
    std::int64_t outboundHandshakeTimeoutMs = 15000;
    std::int64_t outboundUdpPollMs = 10;
    std::int64_t pairAfterRemoveTimeoutMs = kPairAfterRemoveTimeoutMs;
};

[[nodiscard]] SessionRuntimeConfig makeSessionRuntimeConfig(const ServeConfig& config);

}  // namespace logi::flow::cli
