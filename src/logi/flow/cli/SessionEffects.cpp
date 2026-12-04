#include "logi/flow/cli/SessionEffects.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/SocketUtil.hpp"

#include <type_traits>

namespace logi::flow::cli {

bool SessionEffects::operator()(const session::SessionAction& action) {
    namespace s = session;
    return std::visit(
        [&](const auto& value) -> bool {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, s::SendFrame>) {
                return transport.sendControlFrame(value.bytes);
            } else if constexpr (std::is_same_v<T, s::PersistPeer>) {
                return save && save(value.peer);
            } else if constexpr (std::is_same_v<T, s::LocalSettingsUpdated>) {
                // Cache failure is diagnostic only: never reject accepted protocol
                // history, nor turn a failed primary peer save into confirmation.
                if (localSettingsUpdated)
                    localSettingsUpdated(value.body);
            } else if constexpr (std::is_same_v<T, s::ForgetPeer>) {
                if (forget)
                    forget(value.peer);
            } else if constexpr (std::is_same_v<T, s::Diagnostic>) {
                (value.error ? err : out) << value.message << '\n';
            } else if constexpr (std::is_same_v<T, s::KeyboardMapping>) {
                hid.setPeerKeyboardChannel(value.channel);
            } else if constexpr (std::is_same_v<T, s::KeyboardIdentityLearned>) {
                if (learnKeyboard)
                    learnKeyboard(value.identity);
            } else if constexpr (std::is_same_v<T, s::PeerFlowMove>) {
                flow.direction = value.direction;
                flow.position = value.position;
                flow.seen = true;
                ++flow.seq;
                out << "peer InitiateFlowPacket direction=" << flow.direction << " pos=" << fmtFloat(flow.position, 6)
                    << " seq=" << flow.seq << '\n';
            } else if constexpr (std::is_same_v<T, s::SwitchAcknowledged>) {
                flow.ackTarget = value.target;
                flow.ackSeen = true;
                ++flow.ackSeq;
                out << "local InitiateFlow acknowledged targetFlowChannel=" << value.target << " seq=" << flow.ackSeq
                    << '\n';
            } else if constexpr (std::is_same_v<T, s::CancelDeviceSwitches>) {
                hid.cancelPendingSwitches();
            } else if constexpr (std::is_same_v<T, s::PeerSwitchSignal>) {
                if (switchSignal)
                    switchSignal();
            } else if constexpr (std::is_same_v<T, s::SwitchDevice>) {
                const char* source = value.source == s::SwitchDevice::Source::Optimistic     ? "local optimistic"
                                     : value.source == s::SwitchDevice::Source::PeerInitiate ? "peer InitiateFlow"
                                                                                             : "peer acknowledgement";
                hid.switchLocalHidToFlowChannel(value.channel, source, value.toPeer,
                                                value.toPeer ? switchPolicy : HidSwitchPolicy{});
                if (value.toPeer && value.source == s::SwitchDevice::Source::Acknowledgement)
                    hid.resetDedupState();
            } else if constexpr (std::is_same_v<T, s::ClipboardPacket>) {
                if (protocol)
                    static_cast<void>(handleClipboardPacket(transport, protocol->sessionKeyId(), protocol->sessionKey(),
                                                            localHost, clipboard, value.packet.klass,
                                                            value.packet.payload, out, err));
            } else if constexpr (std::is_same_v<T, s::SessionEvent>) {
                if (protocol && lifecycle)
                    lifecycle(value.kind, protocol->snapshot());
            }
            return true;
        },
        action);
}

}  // namespace logi::flow::cli
