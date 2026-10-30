#include "logi/flow/cli/PreSessionControlHandler.hpp"

#include "logi/flow/cli/CliCommon.hpp"

namespace logi::flow::cli {

void PreSessionControlHandler::process() {
    if (!controlEnabled)
        return;
    controlInput.process(controlFd, [&](const std::string& request) -> ControlReply {
        auto response = dispatcher.handleServerControl(splitWhitespace(trim(request)), false, false, {}, false,
                                                        0, 0, {}, {}, {});
        if (auto* pending = std::get_if<PendingControlReply>(&response))
            return std::move(*pending);
        if (auto* immediate = std::get_if<Bytes>(&response))
            return std::move(*immediate);
        switch (std::get<ControlAction>(response)) {
        case ControlAction::Unpair:
            return Bytes("ok local peer state cleared; remote removal unconfirmed\n");
        case ControlAction::EnablePeer:
        case ControlAction::DisablePeer:
            return Bytes("error no active outbound Flow session with known peer\n");
        case ControlAction::AdvertiseClipboardFiles:
        case ControlAction::AdvertiseClipboardText:
            return Bytes("error no active Flow session\n");
        case ControlAction::RefreshDevices:
            return Bytes("error no active Flow session with known peer\n");
        }
        return Bytes("error unsupported control action\n");
    });
}

}  // namespace logi::flow::cli
