#pragma once

#include "logi/flow/lib/protocol/FlowProtocol.hpp"

#include <optional>

namespace logi::flow::session {

// Logical ownership is distinct from connection/pairing readiness. Native
// GlobalInfo accepts SetOwner without replying. Only positive local mouse
// observations may originate a local claim; an ACK or keyboard is not evidence.
class FlowOwnership {
public:
    void beginSession() { localMouse_.reset(); pendingLocal_ = false; ++revision_; }
    void observeRemote(const lib::SetOwnerPayload& owner) {
        host_ = owner.currentHostName;
        os_ = owner.currentOs;
        known_ = true;
        pendingLocal_ = false;
        ++revision_;
    }
    void observeMouse(std::optional<int> currentHost, std::uint32_t localSlot) {
        const std::optional<bool> local =
            currentHost ? std::optional<bool>(*currentHost == static_cast<int>(localSlot)) : std::nullopt;
        if (local == true && localMouse_ != true)
            pendingLocal_ = true;
        if (local != true)
            pendingLocal_ = false;
        localMouse_ = local;
    }
    bool pendingLocalClaim() const { return pendingLocal_; }
    lib::SetOwnerPayload localClaim(const std::string& localHost) const { return {host_, os_, localHost, 2}; }
    void commitLocalClaim(const std::string& localHost) {
        host_ = localHost; os_ = 2; known_ = true; pendingLocal_ = false; ++revision_;
    }
    const std::string& host() const { return host_; }
    unsigned os() const { return os_; }
    bool known() const { return known_; }
    std::optional<bool> localMouse() const { return localMouse_; }
    std::uint64_t revision() const { return revision_; }

private:
    std::string host_;
    std::uint8_t os_ = 0;
    bool known_ = false;
    bool pendingLocal_ = false;
    std::optional<bool> localMouse_;
    std::uint64_t revision_ = 0;
};

} // namespace logi::flow::session
