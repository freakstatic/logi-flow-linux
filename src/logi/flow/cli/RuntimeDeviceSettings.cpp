#include "logi/flow/cli/RuntimeDeviceSettings.hpp"

#include <ostream>
#include <utility>

namespace logi::flow::cli {

RuntimeDeviceSettings::RuntimeDeviceSettings(DaemonSettings settings, RuntimeDeviceSettingsServices services,
                                           std::ostream& out, std::ostream& err)
    : settings_(std::move(settings)), services_(std::move(services)), out_(out), err_(err) {}

void RuntimeDeviceSettings::initialize() {
    if (settings_.keyboardDevice && services_.probeKeyboardChannel) {
        const auto host = services_.probeKeyboardChannel(settings_);
        if (host && *host >= 0 && *host <= 3 && settings_.keyboardDevice->lastKnownFlowChannel != host) {
            settings_.keyboardDevice->lastKnownFlowChannel = host;
            if (!services_.save || !services_.save(settings_))
                err_ << "warning: could not persist observed local keyboard host index\n";
        }
    }
    static_cast<void>(apply(false));
}

lib::Bytes RuntimeDeviceSettings::apply(bool verbose) {
    lib::setConfiguredKeyboardIdentity({});
    if (settings_.keyboardDevice) {
        const auto& keyboard = *settings_.keyboardDevice;
        const std::string identity = !keyboard.uniq.empty() ? keyboard.uniq : keyboard.path;
        keyboardChannel_ = keyboard.lastKnownFlowChannel && *keyboard.lastKnownFlowChannel >= 0 &&
                                   *keyboard.lastKnownFlowChannel <= 3
                               ? static_cast<std::uint32_t>(*keyboard.lastKnownFlowChannel)
                               : lib::unsetSettingsKeyboardChannel();
        keyboardLinkTail_ = lib::makeKeyboardLinkTail(identity, "keyboard", 84);
        if (keyboard.protocolDeviceId) {
            auto bytes = lib::makeDeviceIdentityFromUniq(keyboard.uniq);
            if (bytes.size() == 8) {
                const auto id = *keyboard.protocolDeviceId;
                for (unsigned byte = 0; byte < 4; ++byte)
                    bytes[byte] = static_cast<char>(id >> (24 - byte * 8));
                lib::setConfiguredKeyboardIdentity(std::move(bytes));
            }
        }
        if (verbose)
            out_ << "reloaded keyboard device " << keyboard.path << '\n';
        return "ok keyboard-link enabled\n";
    }
    keyboardChannel_ = lib::unsetSettingsKeyboardChannel();
    keyboardLinkTail_.clear();
    if (verbose)
        out_ << "reloaded keyboard settings: no keyboard configured\n";
    return "ok keyboard-link disabled\n";
}

lib::Bytes RuntimeDeviceSettings::reload() {
    settings_ = services_.load();
    return apply(true);
}

lib::Bytes RuntimeDeviceSettings::keyboardSerialIdentity() const {
    return settings_.keyboardDevice ? lib::makeDeviceIdentityFromUniq(settings_.keyboardDevice->uniq) : lib::Bytes{};
}

void RuntimeDeviceSettings::observeKeyboardIdentity(const lib::Bytes& payload) {
    if (!settings_.keyboardDevice)
        return;
    const auto identity = payload.size() == 8 ? std::optional(payload) : lib::parseSettingsKeyboardIdentity(payload);
    const auto serial = keyboardSerialIdentity();
    if (!identity || serial.size() != 8 || identity->substr(4) != serial.substr(4))
        return;
    const auto id = lib::readU32BeAt(*identity, 0);
    if (settings_.keyboardDevice->protocolDeviceId != id) {
        settings_.keyboardDevice->protocolDeviceId = id;
        if (!services_.save || !services_.save(settings_))
            err_ << "warning: could not persist verified keyboard protocol identity\n";
    }
    lib::setConfiguredKeyboardIdentity(*identity);
}

}  // namespace logi::flow::cli
