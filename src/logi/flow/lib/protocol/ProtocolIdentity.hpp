#pragma once

#include "logi/flow/lib/protocol/MarconiCrypto.hpp"

#include <string_view>

namespace logi::flow::lib {

// One physical Flow device, not a hostname or HID path. Empty keyboard means
// unknown/disabled. ProtocolContext never consults the legacy global setters.
struct ProtocolIdentity {
    Bytes device;
    Bytes keyboard;
};

[[nodiscard]] ProtocolIdentity legacyIdentitySnapshot();
[[nodiscard]] Bytes makeDeviceIdentityFromUniq(std::string_view uniq);
void setConfiguredDeviceIdentity(Bytes identity);
void clearConfiguredDeviceIdentity();
// Native ID/serial supplied from verified metadata; empty clears it.
void setConfiguredKeyboardIdentity(Bytes identity);
[[nodiscard]] Bytes configuredKeyboardIdentity();

}  // namespace logi::flow::lib
