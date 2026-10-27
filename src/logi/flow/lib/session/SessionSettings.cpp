#include "logi/flow/lib/session/SessionSettings.hpp"

namespace logi::flow::session {
namespace {

bool confirmsPeerRows(const lib::SettingsReplyPlan& topology) {
    return topology.action == lib::SettingsReplyPlan::Action::Reply && topology.peerRowConfirmed &&
           !topology.duplicateLocalRows;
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
                                          bool peerAlreadyConfirmed, int repliesSent) {
    auto topology =
        lib::analyzeSettingsReplyPlan(rows, peer.localHostName, peer.localChannel, peer.peerHostName, peer.peerChannel);
    topology.localKeyboardChannel = lib::KeyboardChannelId(peer.localKeyboardChannel);
    OutboundSettingsPlan plan;
    plan.peerRowsConfirmed = confirmsPeerRows(topology);
    // Preserve outbound's echoed counter. Counter+1/corrected-follow-up behavior
    // is an unresolved compatibility question, not part of this extraction.
    plan.reply = {
        .localChannel = topology.localChannel,
        .localKeyboardChannel = topology.localKeyboardChannel,
        .peerChannel = topology.peerChannel,
        .peerKeyboardChannel = topology.peerKeyboardChannel,
        .counter = lib::SettingsCounterValue(receivedCounter),
    };
    if (topology.action == lib::SettingsReplyPlan::Action::RemoveFromFlow) {
        plan.action = OutboundSettingsPlan::Action::RemoveFromFlow;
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
    } else if (mode == OutboundSettingsMode::PostRemovePairing && plan.peerRowsConfirmed) {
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
