#pragma once

#include "logi/flow/lib/protocol/FlowProtocol.hpp"

#include <cstddef>
#include <optional>

namespace logi::flow::lib {

[[nodiscard]] Bytes inflateClipboardPayload(const Bytes& data);

[[nodiscard]] Bytes inflateClipboardPayload(const Bytes& data, std::size_t maxOutputBytes);

[[nodiscard]] std::optional<Bytes> inflateClipboardPayloadChecked(const Bytes& data, std::size_t maxOutputBytes);

[[nodiscard]] Bytes deflateClipboardPayload(const Bytes& data);

}
