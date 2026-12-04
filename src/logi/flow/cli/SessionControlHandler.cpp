#include "logi/flow/cli/SessionControlHandler.hpp"

#include "logi/flow/cli/CliClipboard.hpp"
#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/SessionControlBridge.hpp"

#include <sys/socket.h>

namespace logi::flow::cli {

void SessionControlHandler::process() {
    if (!controlEnabled)
        return;
    controlInput.process(controlFd, [&](const std::string& request) -> ControlReply {
        importControlState(protocol, peerState, localKeyboardChannel, keyboardLinkTail,
                           protocol.snapshot().lastSettingsCounter);
        const auto tokens = splitWhitespace(trim(request));
        const auto& state = protocol.snapshot();
        auto response = dispatcher.handleServerControl(
            tokens, outbound ? state.active : state.connected, state.readiness.ready(), state.peerHostName,
            state.peerChannelKnown, state.peerChannel, static_cast<int>(state.frames), protocol.sessionKeyId(),
            [&](const ControlSwitchRequest& command) { return switchHost(command); },
            [&](std::string* message) {
                if (!state.connected || !state.peerChannelKnown || transport.descriptor() < 0)
                    return false;
                const auto removed = protocol.removePeer();
                if (message)
                    *message = "sent Flow removal SettingsPacket";
                return removed && removed.value();
            });
        if (auto* pending = std::get_if<PendingControlReply>(&response))
            return std::move(*pending);
        if (auto* immediate = std::get_if<Bytes>(&response))
            return std::move(*immediate);
        return apply(std::get<ControlAction>(response), tokens);
    });
}

Bytes SessionControlHandler::switchHost(const ControlSwitchRequest& request) {
    if (outbound && (transport.descriptor() < 0 || protocol.sessionKeyId().empty() || protocol.sessionKey().empty()))
        return "error no active Flow session\n";
    switchPolicy = request.hid;
    const bool queued = outbound && !protocol.snapshot().readiness.ownerHandshakeObserved();
    const auto sent = protocol.submitSwitch(
        {
            .direction = request.direction,
            .position = static_cast<float>(request.position),
            .count = request.count,
            .adaptiveRetry = request.adaptiveRetry,
            .notBefore = std::nullopt,
        },
        session::SessionTime::now());
    if (!sent || sent.value() == session::SwitchSubmission::TransportRejected)
        return "error failed to send InitiateFlowPacket\n";
    if (outbound)
        return queued ? "ok switch queued; waiting for peer owner/heartbeat\n" : "ok switch requested\n";
    out << "control sent InitiateFlowPacket; local HID policy applied; awaiting peer SetCurrentHost confirmation\n";
    return "ok switch requested direction=" + std::to_string(request.direction) + " pos=" + fmtFloat(request.position) +
           " count=" + std::to_string(request.count) + "\n";
}

Bytes SessionControlHandler::apply(ControlAction action, const Args& tokens) {
    const auto& state = protocol.snapshot();
    switch (action) {
        case ControlAction::Unpair:
            unpairRequested = true;
            if (transport.descriptor() >= 0)
                shutdown(transport.descriptor(), SHUT_WR);
            // Dispatcher already cleared persisted state. Do not re-import a stale snapshot.
            importControlState(protocol, peerState, localKeyboardChannel, keyboardLinkTail, state.lastSettingsCounter);
            protocol.close();
            return "ok local peer state cleared; remote removal unconfirmed\n";
        case ControlAction::EnablePeer:
        case ControlAction::DisablePeer:
        case ControlAction::RefreshDevices: {
            const bool refresh = action == ControlAction::RefreshDevices;
            if (refresh)
                importControlState(protocol, peerState, localKeyboardChannel, keyboardLinkTail,
                                   state.lastSettingsCounter);
            if (!state.connected || !state.peerChannelKnown ||
                (outbound &&
                 (transport.descriptor() < 0 || protocol.sessionKeyId().empty() || protocol.sessionKey().empty()))) {
                return outbound ? "error no active outbound Flow session with known peer\n"
                                : "error no active Flow session with known peer\n";
            }
            const auto counterText = tokenValue(tokens, "counter");
            const auto explicitCounter = outbound && !counterText.empty() ? parseInt(counterText) : std::nullopt;
            if (!refresh && outbound && !explicitCounter && state.lastSettingsCounter == 0)
                return "error outbound settings counter unknown; pass counter=N\n";
            auto counter = state.lastSettingsCounter;
            return applySessionSettings(
                protocol, peerState, counter,
                refresh ? std::nullopt : std::optional(action == ControlAction::EnablePeer),
                explicitCounter ? std::optional(static_cast<std::uint32_t>(*explicitCounter)) : std::nullopt);
        }
        case ControlAction::AdvertiseClipboardFiles:
        case ControlAction::AdvertiseClipboardText: {
            std::string message;
            auto reply = action == ControlAction::AdvertiseClipboardFiles
                             ? sendClipboardFileControlFrames(transport, protocol.sessionKeyId(), protocol.sessionKey(),
                                                              localHostName, clipboardState, tokens, &message)
                             : sendClipboardControlFrames(transport, protocol.sessionKeyId(), protocol.sessionKey(),
                                                          localHostName, clipboardState, tokens, &message);
            if (reply.starts_with("ok"))
                out << "control " << message << '\n';
            return reply;
        }
    }
    return "error unsupported session action\n";
}

}  // namespace logi::flow::cli
