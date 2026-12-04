#pragma once

#include "logi/flow/lib/protocol/Channels.hpp"
#include "logi/flow/lib/protocol/MarconiCrypto.hpp"

#include <optional>
#include <string>
#include <vector>

namespace logi::flow::lib {

struct SettingsRow {
    // Source compatibility: native rows remain full even when this is true.
    bool isCompact = false;
    std::uint32_t channel = 0;
    std::uint32_t keyboardChannel = 0;
    std::string hostName;
    std::uint8_t enabled = 0;
};

struct SettingsReplyPlan {
    enum class Action {
        Reply,
        Defer,
        RemoveFromFlow
    };
    Action action = Action::Defer;
    FlowChannelId localChannel;
    KeyboardChannelId localKeyboardChannel;
    FlowChannelId peerChannel;
    KeyboardChannelId peerKeyboardChannel;
    bool peerRowConfirmed = false;
    bool duplicateLocalRows = false;
};

struct SettingsPreferences {
    std::string layout = "horizontal";
    bool on = true;
    bool ctrlKey = false;
    bool copyPaste = true;
    bool dragDrop = true;
    bool hotCorners = false;
    bool keyboardLink = false;
};

struct SettingsPacket {
    std::string localHostName;
    std::uint32_t localChannel = 0;
    std::uint32_t localKeyboardChannel = unsetSettingsKeyboardChannel();
    std::string peerHostName;
    std::uint32_t peerChannel = 0;
    std::uint32_t peerKeyboardChannel = unsetSettingsKeyboardChannel();
    std::uint32_t counter = 0;
    bool peerEnabled = true;
    bool localEnabled = true;
    std::vector<SettingsRow> templateRows;
    // A native reconciliation copies preferences; ordinary builders retain
    // their existing defaults when this is not supplied.
    std::optional<SettingsPreferences> preferences = std::nullopt;
};

struct DecodedSettings {
    std::uint32_t counter = 0;
    std::vector<SettingsRow> rows;
    std::optional<Bytes> keyboardIdentity;
    std::uint32_t senderChannel = unsetSettingsKeyboardChannel();
    SettingsPreferences preferences;
};

struct HostRemovalSettings {
    Bytes broadcastBody;  // Only the target hostname is the native removal marker.
    Bytes localBody;      // Same table/revision with only that hostname empty.
};

// Native v1 contains three full rows, including vacant slots. Builders return
// empty bytes for unrepresentable topologies; template rows never become compact.
[[nodiscard]] Bytes makeSettingsBody(const std::string& localHostName, std::uint32_t localChannel,
                                     const std::string& peerHostName, std::uint32_t peerChannel,
                                     std::uint32_t settingsCounter, bool peerEnabled, bool localEnabled,
                                     std::uint32_t localKeyboardChannel, std::uint32_t peerKeyboardChannel);
[[nodiscard]] Bytes makeSettingsBody(const std::string& localHostName, std::uint32_t localChannel,
                                     const std::string& peerHostName, std::uint32_t peerChannel,
                                     std::uint32_t settingsCounter, bool peerEnabled, bool localEnabled,
                                     std::uint32_t peerKeyboardChannel = 0);
[[nodiscard]] Bytes makeRemoveFromFlowSettingsBody(std::uint32_t localChannel, std::uint32_t peerChannel,
                                                   std::uint32_t settingsCounter);
[[nodiscard]] Bytes makeSettingsBodyFromTemplateRows(const std::vector<SettingsRow>& templateRows,
                                                     const std::string& localHostName, std::uint32_t localChannel,
                                                     std::uint32_t localKeyboardChannel,
                                                     const std::string& peerHostName, std::uint32_t peerChannel,
                                                     std::uint32_t peerKeyboardChannel, std::uint32_t settingsCounter,
                                                     bool peerEnabled, bool localEnabled);
[[nodiscard]] std::uint32_t settingsCounterFromPayload(const Bytes& payload, std::uint32_t fallback);
[[nodiscard]] std::vector<SettingsRow> parseSettingsRows(const Bytes& payload);
[[nodiscard]] SettingsReplyPlan analyzeSettingsReplyPlan(const std::vector<SettingsRow>& rows,
                                                         const std::string& localHostName, std::uint32_t localChannel,
                                                         const std::string& peerHostName, std::uint32_t peerChannel);
[[nodiscard]] std::optional<Bytes> parseSettingsKeyboardIdentity(const Bytes& payload);

}  // namespace logi::flow::lib
