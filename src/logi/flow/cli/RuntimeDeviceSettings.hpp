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
    RuntimeDeviceSettings(DaemonSettings settings, RuntimeDeviceSettingsServices services,
                          std::ostream& out, std::ostream& err);
    RuntimeDeviceSettings(const RuntimeDeviceSettings&) = delete;
    RuntimeDeviceSettings& operator=(const RuntimeDeviceSettings&) = delete;

    void initialize();
    [[nodiscard]] lib::Bytes reload();
    void observeKeyboardIdentity(const lib::Bytes& payload);
    [[nodiscard]] lib::Bytes keyboardSerialIdentity() const;

    // Stable borrowed storage: the HID worker and active sessions see reloads.
    [[nodiscard]] const DaemonSettings& settings() const { return settings_; }
    [[nodiscard]] const std::uint32_t& keyboardChannel() const { return keyboardChannel_; }
    [[nodiscard]] const lib::Bytes& keyboardLinkTail() const { return keyboardLinkTail_; }

private:
    lib::Bytes apply(bool verbose);
    DaemonSettings settings_;
    RuntimeDeviceSettingsServices services_;
    std::ostream& out_;
    std::ostream& err_;
    std::uint32_t keyboardChannel_ = lib::unsetSettingsKeyboardChannel();
    lib::Bytes keyboardLinkTail_;
};

}  // namespace logi::flow::cli
