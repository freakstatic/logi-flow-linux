#pragma once

#include "logi/flow/cli/ControlReply.hpp"

namespace logi::flow::cli {

// Internal session work, never serialized onto the local TCP connection.
enum class ControlAction {
    Unpair,
    EnablePeer,
    DisablePeer,
    RefreshDevices,
    AdvertiseClipboardText,
    AdvertiseClipboardFiles
};

using ControlDispatchResult = std::variant<Bytes, PendingControlReply, ControlAction>;

}  // namespace logi::flow::cli
