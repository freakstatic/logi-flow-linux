#include "logi/flow/cli/RuntimeDeviceSettings.hpp"

#include <ostream>
#include <utility>

namespace logi::flow::cli {

namespace {
bool isValidKeyboardIdentity(const lib::Bytes& identity) {
    return identity.size() == 8 && lib::readU32BeAt(identity, 0) != 0xffffffffu &&
           lib::readU32BeAt(identity, 4) != 0xffffffffu;
}
}

RuntimeDeviceSettings::RuntimeDeviceSettings(DaemonSettings settings, RuntimeDeviceSettingsServices services,
                                             std::ostream& out, std::ostream& err)
    : _settings(std::move(settings)), _services(std::move(services)), _out(out), _err(err) {
}

void RuntimeDeviceSettings::initialize() {
    if (_settings.keyboardDevice && _services.probeKeyboardChannel) {
        const auto host = _services.probeKeyboardChannel(_settings);
        if (host && *host >= 0 && *host <= 3 && _settings.keyboardDevice->lastKnownFlowChannel != host) {
            _settings.keyboardDevice->lastKnownFlowChannel = host;
            if (!_services.save || !_services.save(_settings))
                _err << "warning: could not persist observed local keyboard host index\n";
        }
    }
    static_cast<void>(apply(false));
}

lib::Bytes RuntimeDeviceSettings::apply(bool verbose) {
    _keyboard_identity.clear();
    if (_settings.keyboardDevice) {
        const auto& keyboard = *_settings.keyboardDevice;
        const std::string identity = !keyboard.uniq.empty() ? keyboard.uniq : keyboard.path;
        _keyboard_channel =
            keyboard.lastKnownFlowChannel && *keyboard.lastKnownFlowChannel >= 0 && *keyboard.lastKnownFlowChannel <= 3
                ? static_cast<std::uint32_t>(*keyboard.lastKnownFlowChannel)
                : lib::unsetSettingsKeyboardChannel();
        _keyboard_link_tail = lib::makeKeyboardLinkTail(identity, "keyboard", 84);
        if (keyboard.protocolDeviceId) {
            auto bytes = lib::makeDeviceIdentityFromUniq(keyboard.uniq);
            if (bytes.size() == 8) {
                const auto id = *keyboard.protocolDeviceId;
                for (unsigned byte = 0; byte < 4; ++byte)
                    bytes[byte] = static_cast<char>(id >> (24 - byte * 8));
                if (isValidKeyboardIdentity(bytes))
                    _keyboard_identity = std::move(bytes);
            }
        }
        if (verbose)
            _out << "reloaded keyboard device " << keyboard.path << '\n';
        return "ok keyboard-link enabled\n";
    }
    _keyboard_channel = lib::unsetSettingsKeyboardChannel();
    _keyboard_link_tail.clear();
    if (verbose)
        _out << "reloaded keyboard settings: no keyboard configured\n";
    return "ok keyboard-link disabled\n";
}

lib::Bytes RuntimeDeviceSettings::reload() {
    _settings = _services.load();
    return apply(true);
}

lib::Bytes RuntimeDeviceSettings::keyboardSerialIdentity() const {
    return _settings.keyboardDevice ? lib::makeDeviceIdentityFromUniq(_settings.keyboardDevice->uniq) : lib::Bytes{};
}

void RuntimeDeviceSettings::observeKeyboardIdentity(const lib::Bytes& payload) {
    if (!_settings.keyboardDevice || !isValidKeyboardIdentity(payload))
        return;
    const auto serial = keyboardSerialIdentity();
    if (serial.size() != 8 || payload.substr(4) != serial.substr(4))
        return;
    const auto id = lib::readU32BeAt(payload, 0);
    if (_settings.keyboardDevice->protocolDeviceId != id) {
        _settings.keyboardDevice->protocolDeviceId = id;
        if (!_services.save || !_services.save(_settings))
            _err << "warning: could not persist verified keyboard protocol identity\n";
    }
    _keyboard_identity = payload;
}

}
