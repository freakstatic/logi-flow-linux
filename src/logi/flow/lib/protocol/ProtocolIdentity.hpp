#pragma once

#include "logi/flow/lib/protocol/FlowProtocol.hpp"

namespace logi::flow::lib {

// One physical Flow device, not a hostname or HID path. Empty keyboard means
// unknown/disabled. ProtocolContext never consults the legacy global setters.
struct ProtocolIdentity {
    Bytes device;
    Bytes keyboard;
};

[[nodiscard]] ProtocolIdentity legacyIdentitySnapshot();

}  // namespace logi::flow::lib
