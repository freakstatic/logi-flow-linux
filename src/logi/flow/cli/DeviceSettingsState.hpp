#pragma once

#include "logi/flow/cli/DaemonSettings.hpp"
#include "logi/flow/lib/ProtocolContext.hpp"

#include <iosfwd>
#include <optional>
#include <string>

namespace logi::flow::cli {

// Device-local Settings history only. This store deliberately has no PeerState,
// connection, ownership, or endpoint API, and survives all peer-file cleanup.
class DeviceSettingsState {
public:
    DeviceSettingsState(std::string stateFile, const std::optional<ConfiguredFlowDevice>& device,
                        lib::ProtocolIdentity identity, std::ostream& err);

    [[nodiscard]] static std::optional<std::string> physicalKey(const ConfiguredFlowDevice& device);
    void load(); // Startup only; never reload over newer in-memory history.
    // Exact engine-selected snapshot, not a counter maximum. A disk failure
    // returns false but retains the accepted body in memory.
    bool update(const lib::Bytes& body);
    // Explicit offline unpair bookkeeping. Already-local-only engine removal
    // snapshots are unchanged, including their revision and preferences.
    bool clearPeerTopology(const std::string& localHost, std::uint32_t localChannel);
    [[nodiscard]] const lib::Bytes& body() const { return body_; }
    [[nodiscard]] const std::string& path() const { return path_; }
    [[nodiscard]] bool enabled() const { return !path_.empty(); }

private:
    bool validate(const lib::Bytes& body) const;
    bool save() const;
    void diagnose(const std::string& reason) const;

    std::string directory_;
    std::string key_;
    std::string path_;
    std::optional<lib::ProtocolContext> protocol_;
    std::ostream& err_;
    lib::Bytes body_;
    bool loaded_ = false;
};

}  // namespace logi::flow::cli
