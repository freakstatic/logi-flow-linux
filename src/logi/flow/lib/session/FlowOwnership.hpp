#pragma once

#include "logi/flow/lib/protocol/FlowProtocol.hpp"

#include <optional>

namespace logi::flow::session {

// Logical ownership is distinct from connection/pairing readiness. Native
// GlobalInfo accepts SetOwner without replying. Only positive local mouse
// observations may originate a local claim; an ACK or keyboard is not evidence.
class FlowOwnership {
public:
    void beginSession() {
        _local_mouse.reset();
        _pending_local = false;
        ++_revision;
    }
    void observeRemote(const lib::SetOwnerPayload& owner) {
        _host = owner.currentHostName;
        _os = owner.currentOs;
        _known = true;
        _pending_local = false;
        ++_revision;
    }
    void observeMouse(std::optional<int> currentHost, std::uint32_t localSlot) {
        const std::optional<bool> local =
            currentHost ? std::optional<bool>(*currentHost == static_cast<int>(localSlot)) : std::nullopt;
        if (local == true && _local_mouse != true)
            _pending_local = true;
        if (local != true)
            _pending_local = false;
        _local_mouse = local;
    }
    bool pendingLocalClaim() const { return _pending_local; }
    lib::SetOwnerPayload localClaim(const std::string& localHost) const { return {_host, _os, localHost, 2}; }
    void commitLocalClaim(const std::string& localHost) {
        _host = localHost;
        _os = 2;
        _known = true;
        _pending_local = false;
        ++_revision;
    }
    const std::string& host() const { return _host; }
    unsigned os() const { return _os; }
    bool known() const { return _known; }
    std::optional<bool> localMouse() const { return _local_mouse; }
    std::uint64_t revision() const { return _revision; }

private:
    std::string _host;
    std::uint8_t _os = 0;
    bool _known = false;
    bool _pending_local = false;
    std::optional<bool> _local_mouse;
    std::uint64_t _revision = 0;
};

}  // namespace logi::flow::session
