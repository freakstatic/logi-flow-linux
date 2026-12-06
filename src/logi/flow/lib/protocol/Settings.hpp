#pragma once

#include "logi/flow/lib/protocol/Channels.hpp"
#include "logi/flow/lib/protocol/MarconiCrypto.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace logi::flow::lib {

struct SettingsRow {
    bool isCompact{false};
    std::uint32_t channel{0};
    std::uint32_t keyboardChannel{0};
    std::string hostName;
    std::uint8_t enabled{0};
};

struct SettingsReplyPlan {
    enum class Action {
        Reply,
        Defer,
        RemoveFromFlow
    };
    Action action{Action::Defer};
    FlowChannelId localChannel;
    KeyboardChannelId localKeyboardChannel;
    FlowChannelId peerChannel;
    KeyboardChannelId peerKeyboardChannel;
    bool peerRowConfirmed{false};
    bool duplicateLocalRows{false};
};

enum class SettingsLayout {
    Unknown,
    Horizontal
};

inline constexpr std::string_view kHorizontalSettingsLayout{"horizontal"};

struct SettingsPreferences {
    std::string layout{kHorizontalSettingsLayout};
    bool on{true};
    bool ctrlKey{false};
    bool copyPaste{true};
    bool dragDrop{true};
    bool hotCorners{false};
    bool keyboardLink{false};

    [[nodiscard]] SettingsLayout layoutKind() const noexcept {
        return layout == kHorizontalSettingsLayout ? SettingsLayout::Horizontal : SettingsLayout::Unknown;
    }
};

struct SettingsPacket {
    std::string localHostName;
    std::uint32_t localChannel{0};
    std::uint32_t localKeyboardChannel = unsetSettingsKeyboardChannel();
    std::string peerHostName;
    std::uint32_t peerChannel{0};
    std::uint32_t peerKeyboardChannel = unsetSettingsKeyboardChannel();
    std::uint32_t counter{0};
    bool peerEnabled{true};
    bool localEnabled{true};
    std::vector<SettingsRow> templateRows{};

    std::optional<SettingsPreferences> preferences{std::nullopt};
};

struct DecodedSettings {
    std::uint32_t counter{0};
    std::vector<SettingsRow> rows;
    std::optional<Bytes> keyboardIdentity;
    std::uint32_t senderChannel = unsetSettingsKeyboardChannel();
    SettingsPreferences preferences;
};

struct HostRemovalSettings {
    Bytes broadcastBody;
    Bytes localBody;
};

[[nodiscard]] SettingsReplyPlan analyzeSettingsReplyPlan(const std::vector<SettingsRow>& rows,
                                                         const std::string& localHostName, std::uint32_t localChannel,
                                                         const std::string& peerHostName, std::uint32_t peerChannel);

}
