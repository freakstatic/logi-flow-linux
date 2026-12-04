#include "logi/flow/lib/ProtocolContext.hpp"

bool legacyContextHeaders() {
    namespace w = logi::flow::lib;
    const auto context = w::ProtocolContext::create({w::Bytes(8, 'd'), {}});
    return context && w::hexToBytes(w::kBootstrapKeyHex).size() == 32 && w::kSettingsInnerPad == 84 &&
           w::ClipboardPacketKind::Update != w::ClipboardPacketKind::Unknown;
}
