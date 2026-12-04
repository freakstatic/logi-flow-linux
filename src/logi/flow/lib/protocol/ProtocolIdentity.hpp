#pragma once

#include "logi/flow/lib/protocol/MarconiCrypto.hpp"

#include <string_view>

namespace logi::flow::lib {

struct ProtocolIdentity {
    Bytes device;
    Bytes keyboard;
};

[[nodiscard]] Bytes defaultDeviceIdentity();
[[nodiscard]] Bytes makeDeviceIdentityFromUniq(std::string_view uniq);
[[nodiscard]] ProtocolIdentity makeProtocolIdentityForUniq(std::string_view uniq);

}
