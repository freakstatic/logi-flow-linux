#pragma once

#include "logi/flow/cli/DaemonSettings.hpp"
#include "logi/flow/lib/FlowProtocol.hpp"

#include <functional>
#include <iosfwd>

namespace logi::flow::cli {

struct RuntimeDeviceSettingsServices {
    std::function<DaemonSettings()> load;
    std::function<bool(const DaemonSettings&)> save;

    std::function<std::optional<std::uint32_t>(const DaemonSettings&)> probeKeyboardChannel;
};

class RuntimeDeviceSettings {
public:
    RuntimeDeviceSettings(DaemonSettings settings, RuntimeDeviceSettingsServices services, std::ostream& out,
                          std::ostream& err);
    RuntimeDeviceSettings(const RuntimeDeviceSettings&) = delete;
    RuntimeDeviceSettings& operator=(const RuntimeDeviceSettings&) = delete;

    void initialize();
    [[nodiscard]] lib::Bytes reload();
    void observeKeyboardIdentity(const lib::Bytes& payload);
    [[nodiscard]] lib::Bytes keyboardSerialIdentity() const;

    [[nodiscard]] const DaemonSettings& settings() const { return _settings; }
    [[nodiscard]] const std::uint32_t& keyboardChannel() const { return _keyboard_channel; }
    [[nodiscard]] const lib::Bytes& keyboardIdentity() const { return _keyboard_identity; }
    [[nodiscard]] const lib::Bytes& keyboardLinkTail() const { return _keyboard_link_tail; }

private:
    lib::Bytes apply(bool verbose);
    DaemonSettings _settings;
    RuntimeDeviceSettingsServices _services;
    std::ostream& _out;
    std::ostream& _err;
    std::uint32_t _keyboard_channel = lib::unsetSettingsKeyboardChannel();
    lib::Bytes _keyboard_identity;
    lib::Bytes _keyboard_link_tail;
};

}
