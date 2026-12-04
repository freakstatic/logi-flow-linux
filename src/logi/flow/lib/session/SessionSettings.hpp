#pragma once

#include "logi/flow/lib/protocol/FlowProtocol.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace logi::flow::session {

// Pure session policy over decoded rows. The protocol library remains the
// authority for topology validation and Windows channel conversions.
struct SettingsPeerContext {
    std::string localHostName;
    std::uint32_t localChannel = 0;
    std::uint32_t localKeyboardChannel = 0;
    std::string peerHostName;
    std::uint32_t peerChannel = 0;
};

struct SettingsReplyParameters {
    lib::FlowChannelId localChannel;
    lib::KeyboardChannelId localKeyboardChannel;
    lib::FlowChannelId peerChannel;
    lib::KeyboardChannelId peerKeyboardChannel;
    lib::SettingsCounterValue counter;
};

struct InboundSettingsPlan {
    bool removeFromFlow = false;
    bool peerRowsConfirmed = false;
    bool sendReply = false;
    SettingsReplyParameters reply;
};

enum class OutboundSettingsMode {
    SavedReconnect,
    FreshPairing,
    PostRemovePairing
};

struct SettingsReconciliationContext {
    std::optional<std::uint32_t> senderChannel;
    std::uint32_t localCounter = 0;
    bool localRowReplied = false;
    bool peerFlowEnabled = true;
};

struct OutboundSettingsPlan {
    enum class Action {
        RemoveFromFlow,
        DeferProvisional,
        SavedReconnect,
        Defer,
        FinalizeWithoutReply,
        Reply,
        ReplyLimitReached,
        ReconcileLocalRow,
    };

    Action action = Action::Defer;
    bool peerRowsConfirmed = false;
    bool sendReply = false;
    SettingsReplyParameters reply;
};

// No socket access, persistence, readiness changes, encryption, or side effects.
// Callers apply these decisions at their existing direction-specific points.
InboundSettingsPlan planInboundSettings(const std::vector<lib::SettingsRow>& rows, const SettingsPeerContext& peer,
                                        std::uint32_t receivedCounter, bool replyAlreadySent, bool keyboardConfigured);
OutboundSettingsPlan planOutboundSettings(const std::vector<lib::SettingsRow>& rows, const SettingsPeerContext& peer,
                                          std::uint32_t receivedCounter, OutboundSettingsMode mode,
                                          bool peerAlreadyConfirmed, int repliesSent,
                                          const SettingsReconciliationContext& reconciliation = {});

}  // namespace logi::flow::session
