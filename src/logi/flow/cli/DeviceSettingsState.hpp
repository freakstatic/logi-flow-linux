#pragma once

#include "logi/flow/cli/DaemonSettings.hpp"
#include "logi/flow/lib/ProtocolContext.hpp"

#include <iosfwd>
#include <optional>
#include <string>

namespace logi::flow::cli {

class DeviceSettingsState {
public:
    DeviceSettingsState(std::string stateFile, const std::optional<ConfiguredFlowDevice>& device,
                        lib::ProtocolIdentity identity, std::ostream& err);

    [[nodiscard]] static std::optional<std::string> physicalKey(const ConfiguredFlowDevice& device);
    void load();

    bool update(const lib::Bytes& body);

    bool clearPeerTopology(const std::string& localHost, std::uint32_t localChannel);
    [[nodiscard]] const lib::Bytes& body() const { return _body; }
    [[nodiscard]] const std::string& path() const { return _path; }
    [[nodiscard]] bool enabled() const { return !_path.empty(); }

private:
    bool validate(const lib::Bytes& body) const;
    bool save() const;
    void diagnose(const std::string& reason) const;

    std::string _directory;
    std::string _key;
    std::string _path;
    std::optional<lib::ProtocolContext> _protocol;
    std::ostream& _err;
    lib::Bytes _body;
    bool _loaded = false;
};

}
