#include "logi/flow/cli/SessionRuntimeConfig.hpp"

#include "logi/flow/cli/CliServeConfig.hpp"

namespace logi::flow::cli {

SessionRuntimeConfig makeSessionRuntimeConfig(const ServeConfig& config) {
    return {
        .localChannel = config.localChannel,
        .runForever = config.runForever,
        .manualAdvertise = config.manualAdvertise,
        .noReconnect = config.noReconnect,
        .localHostName = config.localHostName,
        .stateFile = config.stateFile,
        .lastPeerFile = config.lastPeerFile,
        .removeGuardFile = config.removeGuardFile,
        .bootstrapKeyId = lib::hexToBytes(config.bootstrapKeyIdHex),
        .bootstrapKey = lib::hexToBytes(config.bootstrapKeyHex),
    };
}

}  // namespace logi::flow::cli
