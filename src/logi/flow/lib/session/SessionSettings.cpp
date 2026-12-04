#include "logi/flow/lib/session/SessionSettings.hpp"

#include <algorithm>
#include <array>

namespace logi::flow::session {
namespace {

bool confirmsPeerRows(const lib::SettingsReplyPlan& topology) {
    return topology.action == lib::SettingsReplyPlan::Action::Reply && topology.peerRowConfirmed &&
           !topology.duplicateLocalRows;
}

bool canReconcileVacantLocalRow(const std::vector<lib::SettingsRow>& rows, const SettingsPeerContext& peer,
                                std::uint32_t receivedCounter, const SettingsReconciliationContext& context) {
    // Native Device::SetSettings (2.9.994631, 0x1414002bb..0x141400457)
    // inserts its own host into a vacant slot and advances the revision. Limit
    // this new path to a canonical peer-only table from the handshaken peer;
    // occupied/ambiguous topologies keep their existing policy.
    if (!context.peerFlowEnabled || !context.senderChannel || *context.senderChannel != peer.peerChannel ||
        peer.localChannel == peer.peerChannel || peer.localChannel > 2 || peer.peerChannel > 2 ||
        receivedCounter < context.localCounter || rows.size() != 3 || peer.localHostName.empty() ||
        peer.peerHostName.empty() || peer.localHostName == peer.peerHostName)
        return false;
    std::array<bool, 3> channels{};
    for (const auto& row : rows) {
        if (row.isCompact || row.channel > 2 || channels[row.channel] || row.enabled != 1 ||
            (row.channel == peer.peerChannel ? row.hostName != peer.peerHostName : !row.hostName.empty()))
            return false;
        channels[row.channel] = true;
    }
    return true;
}

}  // namespace

InboundSettingsPlan planInboundSettings(const std::vector<lib::SettingsRow>& rows, const SettingsPeerContext& peer,
                                        std::uint32_t receivedCounter, bool replyAlreadySent, bool keyboardConfigured) {
    const auto topology =
        lib::analyzeSettingsReplyPlan(rows, peer.localHostName, peer.localChannel, peer.peerHostName, peer.peerChannel);
    InboundSettingsPlan plan;
    plan.removeFromFlow = topology.action == lib::SettingsReplyPlan::Action::RemoveFromFlow;
    plan.peerRowsConfirmed = confirmsPeerRows(topology);
    // Characterization: inbound replies once even to deferred/unparsed rows.
    // Confirmation and reply eligibility are deliberately separate decisions.
    plan.sendReply = !plan.removeFromFlow && !replyAlreadySent;
    plan.reply = {
        .localChannel = lib::FlowChannelId(peer.localChannel),
        .localKeyboardChannel = lib::KeyboardChannelId(peer.localKeyboardChannel),
        .peerChannel = lib::FlowChannelId(peer.peerChannel),
        .peerKeyboardChannel = lib::KeyboardChannelId(peer.peerChannel),
        .counter = lib::SettingsCounterValue(receivedCounter + 1),
    };
    for (const auto& row : rows) {
        if (!row.isCompact && row.hostName == peer.peerHostName && row.channel == peer.peerChannel) {
            plan.reply.peerChannel = lib::FlowChannelId(row.channel);
            plan.reply.peerKeyboardChannel = lib::KeyboardChannelId(
                row.keyboardChannel == lib::unsetSettingsKeyboardChannel() ? row.channel : row.keyboardChannel);
        }
    }
    return plan;
}

OutboundSettingsPlan planOutboundSettings(const std::vector<lib::SettingsRow>& rows, const SettingsPeerContext& peer,
                                          std::uint32_t receivedCounter, OutboundSettingsMode mode,
                                          bool peerAlreadyConfirmed, int repliesSent,
                                          const SettingsReconciliationContext& reconciliation) {
    auto topology =
        lib::analyzeSettingsReplyPlan(rows, peer.localHostName, peer.localChannel, peer.peerHostName, peer.peerChannel);
    topology.localKeyboardChannel = lib::KeyboardChannelId(peer.localKeyboardChannel);
    OutboundSettingsPlan plan;
    plan.peerRowsConfirmed = confirmsPeerRows(topology);
    // Existing confirmed-row branches keep their echoed counter. Only the
    // reconstructed vacant-local-row correction below advances the revision;
    // general reconciliation remains outside this bounded policy.
    plan.reply = {
        .localChannel = topology.localChannel,
        .localKeyboardChannel = topology.localKeyboardChannel,
        .peerChannel = topology.peerChannel,
        .peerKeyboardChannel = topology.peerKeyboardChannel,
        .counter = lib::SettingsCounterValue(receivedCounter),
    };
    if (topology.action == lib::SettingsReplyPlan::Action::RemoveFromFlow) {
        plan.action = OutboundSettingsPlan::Action::RemoveFromFlow;
    } else if (reconciliation.localRowReplied &&
               (!reconciliation.peerFlowEnabled || !reconciliation.senderChannel ||
                *reconciliation.senderChannel != peer.peerChannel || receivedCounter < reconciliation.localCounter)) {
        plan.peerRowsConfirmed = false;
        plan.action = OutboundSettingsPlan::Action::Defer;
    } else if (mode != OutboundSettingsMode::PostRemovePairing && !peerAlreadyConfirmed &&
               !reconciliation.localRowReplied && repliesSent == 0 &&
               canReconcileVacantLocalRow(rows, peer, receivedCounter, reconciliation)) {
        plan.action = OutboundSettingsPlan::Action::ReconcileLocalRow;
        plan.sendReply = true;
        plan.reply.counter = lib::SettingsCounterValue(receivedCounter + 1);
        // Preserve the peer's keyboard mapping, including an unset mapping.
        if (const auto row = std::ranges::find(rows, peer.peerChannel, &lib::SettingsRow::channel); row != rows.end())
            plan.reply.peerKeyboardChannel = lib::KeyboardChannelId(row->keyboardChannel);
    } else if (mode == OutboundSettingsMode::SavedReconnect) {
        if (!peerAlreadyConfirmed && !plan.peerRowsConfirmed) {
            plan.action = OutboundSettingsPlan::Action::DeferProvisional;
        } else {
            // Confirmed saved peers retain their existing permissive reply path.
            plan.action = OutboundSettingsPlan::Action::SavedReconnect;
            plan.sendReply = repliesSent < 1;
        }
    } else if (topology.action == lib::SettingsReplyPlan::Action::Defer) {
        plan.action = OutboundSettingsPlan::Action::Defer;
    } else if ((mode == OutboundSettingsMode::PostRemovePairing || reconciliation.localRowReplied) &&
               plan.peerRowsConfirmed) {
        plan.action = OutboundSettingsPlan::Action::FinalizeWithoutReply;
    } else if (repliesSent < (mode == OutboundSettingsMode::PostRemovePairing ? 2 : 1)) {
        plan.action = OutboundSettingsPlan::Action::Reply;
        plan.sendReply = true;
    } else {
        plan.action = OutboundSettingsPlan::Action::ReplyLimitReached;
    }
    return plan;
}

}  // namespace logi::flow::session
