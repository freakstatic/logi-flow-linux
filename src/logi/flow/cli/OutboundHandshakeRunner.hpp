#pragma once

#include "logi/flow/cli/SessionRuntime.hpp"

namespace logi::flow::cli {

class OutboundHandshakeRunner {
public:
    explicit OutboundHandshakeRunner(SessionRuntimeContext& context) : context_{context} {}

    int run(const std::string& targetIp);

private:
    [[nodiscard]] std::uint32_t localFlowSlot() const noexcept;
    [[nodiscard]] bool udpReadable() const;

    SessionRuntimeContext& context_;
};

}  // namespace logi::flow::cli
