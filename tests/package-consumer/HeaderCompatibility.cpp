#include "logi/flow/lib/ClipboardInflate.hpp"
#include "logi/flow/lib/DevicePackets.hpp"
#include "logi/flow/lib/Discovery.hpp"
#include "logi/flow/lib/FlowProtocol.hpp"
#include "logi/flow/lib/GlobalDataReassembler.hpp"
#include "logi/flow/lib/MarconiCrypto.hpp"
#include "logi/flow/lib/PlaintextPacket.hpp"
#include "logi/flow/lib/ProtocolContext.hpp"
#include "logi/flow/lib/ProtocolIdentity.hpp"
#include "logi/flow/lib/Settings.hpp"
#include "logi/flow/lib/protocol/ClipboardInflate.hpp"
#include "logi/flow/lib/protocol/DevicePackets.hpp"
#include "logi/flow/lib/protocol/Discovery.hpp"
#include "logi/flow/lib/protocol/FlowProtocol.hpp"
#include "logi/flow/lib/protocol/GlobalDataReassembler.hpp"
#include "logi/flow/lib/protocol/MarconiCrypto.hpp"
#include "logi/flow/lib/protocol/PlaintextPacket.hpp"
#include "logi/flow/lib/protocol/ProtocolContext.hpp"
#include "logi/flow/lib/protocol/ProtocolIdentity.hpp"
#include "logi/flow/lib/protocol/Settings.hpp"
#include "logi/flow/lib/session/ClipboardSession.hpp"
#include "logi/flow/lib/session/ClipboardState.hpp"
#include "logi/flow/lib/session/FlowOwnership.hpp"
#include "logi/flow/lib/session/FlowSession.hpp"
#include "logi/flow/lib/session/GroupCoordinator.hpp"
#include "logi/flow/lib/session/GroupHandoff.hpp"
#include "logi/flow/lib/session/GroupPairing.hpp"
#include "logi/flow/lib/session/GroupSettings.hpp"
#include "logi/flow/lib/session/PeerState.hpp"
#include "logi/flow/lib/session/SessionReadiness.hpp"
#include "logi/flow/lib/session/SessionSettings.hpp"
#include "logi/flow/session/ClipboardSession.hpp"
#include "logi/flow/session/ClipboardState.hpp"
#include "logi/flow/session/FlowOwnership.hpp"
#include "logi/flow/session/FlowSession.hpp"
#include "logi/flow/session/PeerState.hpp"
#include "logi/flow/session/SessionReadiness.hpp"
#include "logi/flow/session/SessionSettings.hpp"

int main() {
    logi::flow::session::FlowSession session({}, [](const logi::flow::session::SessionAction&) { return true; });
    session.close();
    const auto emptyBroadcast = logi::flow::session::broadcastGroupSettings({}, {});
    logi::flow::session::GroupCoordinator group;
    return session.snapshot().connected || !emptyBroadcast.failure ||
                   group.pairingOpen(logi::flow::session::Clock::now())
               ? 1
               : 0;
}
