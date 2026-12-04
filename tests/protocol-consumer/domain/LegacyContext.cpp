#include "logi/flow/lib/ProtocolContext.hpp"

// The old forwarding path keeps its historical umbrella surface, while the
// canonical protocol domain headers can be consumed independently.
bool legacyContextHeaders() {
    namespace w = logi::flow::lib;
    const auto context = w::ProtocolContext::create({w::Bytes(8, 'd'), {}});
    return context && w::hexToBytes(w::kBootstrapKeyHex).size() == 32 && w::kSettingsInnerPad == 84 &&
           w::ClipboardPacketKind::Update != w::ClipboardPacketKind::Unknown;
}
