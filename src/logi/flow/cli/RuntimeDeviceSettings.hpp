#pragma once

#include "logi/flow/cli/DaemonSettings.hpp"
#include "logi/flow/lib/FlowProtocol.hpp"

#include <functional>
#include <iosfwd>

namespace logi::flow::cli {

struct RuntimeDeviceSettingsServices {
    std::function<DaemonSettings()> load;
    std::function<bool(const DaemonSettings&)> save;
    // Startup only. Reloading on the tunnel loop must not probe HID.
    std::function<std::optional<int>(const DaemonSettings&)> probeKeyboardChannel;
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

    // Stable borrowed storage: the HID worker and active sessions see reloads.
    [[nodiscard]] const DaemonSettings& settings() const { return _settings; }
    [[nodiscard]] const std::uint32_t& keyboardChannel() const { return _keyboard_channel; }
    [[nodiscard]] const lib::Bytes& keyboardLinkTail() const { return _keyboard_link_tail; }

private:
    lib::Bytes apply(bool verbose);
    DaemonSettings _settings;
    RuntimeDeviceSettingsServices _services;
    std::ostream& _out;
    std::ostream& _err;
    std::uint32_t _keyboard_channel = lib::unsetSettingsKeyboardChannel();
    lib::Bytes _keyboard_link_tail;
};

}  // namespace logi::flow::cli
