#pragma once

#include "logi/flow/cli/SessionRuntime.hpp"

namespace logi::flow::cli {

class OutboundHandshakeRunner {
public:
    explicit OutboundHandshakeRunner(SessionRuntimeContext& context) : _context{context} {}

    int run(const std::string& targetIp);

private:
    [[nodiscard]] std::uint32_t localFlowSlot() const noexcept;
    [[nodiscard]] bool udpReadable() const;

    SessionRuntimeContext& _context;
};

}  // namespace logi::flow::cli
