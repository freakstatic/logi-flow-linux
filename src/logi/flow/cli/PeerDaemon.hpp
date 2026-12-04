#pragma once

#include "logi/flow/cli/CliServeConfig.hpp"
#include "logi/flow/cli/ControlReply.hpp"
#include "logi/flow/cli/HidSwitchPolicy.hpp"
#include "logi/flow/cli/SocketUtil.hpp"
#include "logi/flow/lib/session/FlowSession.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <poll.h>
#include <vector>

namespace logi::flow::cli {

// One coordinator thread owns all connections. Factories are injected so tests
// exercise the production scheduler with socketpairs, never production ports.
class PeerDaemon {
public:
    struct Dial {
        UniqueFd socket;
        bool connecting = false;
    };
    struct Services {
        std::function<bool(const PersistedPeersState&)> save;
        std::function<Dial(const std::string&)> connect;
        std::function<void(const std::string&)> presence;
        std::function<void(const std::string&, std::uint64_t, const session::PeerState&, std::uint32_t,
                           const session::SwitchDevice&, const HidSwitchPolicy&)>
            switchDevice;
        std::function<void(const std::string&, std::uint64_t)> cancelSwitches;
        std::function<void(bool)> setEnabled;
        std::function<void(const session::FlowOwnership&)> ownerChanged;
        std::function<void(const Bytes&)> learnKeyboard;
        std::function<Bytes()> settings;
        std::function<bool(const Bytes&)> saveSettings;
        std::function<PendingControlReply(int, bool, bool)> scan;
        std::function<ControlReply(const Args&)> deviceCommand;
        std::function<void()> reloadDevices;
    };

    PeerDaemon(ServeConfig config, PersistedPeersState saved, Services services, std::ostream& out, std::ostream& err);
    ~PeerDaemon();
    PeerDaemon(const PeerDaemon&) = delete;
    PeerDaemon& operator=(const PeerDaemon&) = delete;

    bool accept(UniqueFd socket, const std::string& address, session::SessionTime now);
    void advance(session::SessionTime now);
    ControlReply control(const Args& tokens);
    bool discovered(const std::string& address, const std::optional<std::uint32_t>& channel,
                    const std::string& hostName, bool initiate, bool discoveryRequest = false);
    void updateKeyboard(std::uint32_t channel, Bytes identity, Bytes serial, Bytes tail);
    void observeMouse(std::optional<bool> local);
    std::vector<int> descriptors() const;
    std::vector<pollfd> pollDescriptors() const;
    int waitMs(session::SessionTime now, int maximum = 50) const;
    bool hasConnections() const;
    std::uint64_t totalFrames() const;
    const PersistedPeersState& peers() const;

private:
    struct Impl;
    std::unique_ptr<Impl> _impl;
};

// Production endpoint factory. The protocol's fixed ports are unchanged.
int runPeerDaemon(ServeConfig config, std::ostream& out, std::ostream& err);

}  // namespace logi::flow::cli
