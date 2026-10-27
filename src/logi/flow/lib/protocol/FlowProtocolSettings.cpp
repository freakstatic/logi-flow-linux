#include "core/Log.hpp"
#include "logi/flow/lib/protocol/FlowProtocolInternal.hpp"
#include "thekogans/util/Buffer.h"

#include <algorithm>
#include <array>
#include <limits>

namespace logi::flow::lib {
namespace tutil = thekogans::util;

namespace {

constexpr std::string_view kSettingsLayout = "horizontal";
constexpr int kSettingsFieldsLength = 14;
constexpr std::size_t kSettingsPeerCount = 3;
constexpr std::array<tutil::ui8, 4> kSettingsFlagsPrefix = {0x01, 0x00, 0x01, 0x01};
constexpr std::array<tutil::ui8, 8> kUnknownKeyboardLinkToken = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};

struct SettingsPayloadHeader {
    std::uint32_t channel = 0;
    std::uint32_t settingsCounter = 0;
    std::string layout;
    int rowsOffset = 0;
};

Bytes makeSettingsPayloadPrefix(const ProtocolIdentity& identity, std::uint32_t localChannel, std::uint32_t settingsCounter) {
    static const std::string layout(kSettingsLayout);
    tutil::NetworkBuffer payload(identity.device.size() + sizeof(tutil::ui32) + sizeof(tutil::ui32) +
                                 tutil::Serializer::Size(layout));
    payload.Write(identity.device.data(), identity.device.size());
    payload << static_cast<tutil::ui32>(flowSlotFromLocalChannel(localChannel))
            << static_cast<tutil::ui32>(settingsCounter) << layout;
    return bytesFromBuffer(payload);
}

Bytes makeSettingsFields(const ProtocolIdentity& context, std::uint32_t localKeyboardChannel, std::uint32_t peerKeyboardChannel) {
    // Native version 1: six bools, keyboardId and keyboardSerialNumber.
    // The former 22-byte blob incorrectly included the first row's channels.
    // Keep the existing flag/identity selection; reconciliation is separate.
    const auto& identity = context.keyboard;
    const bool keyboardChannelsUnknown = localKeyboardChannel == kUnsetChannel && peerKeyboardChannel == kUnsetChannel;
    // This is a HID host index, not a boolean/one-based Flow row selector.
    // The native keyboard path passes it directly to ChangeHost; zero is valid.
    const bool keyboardLinkEnabled = localKeyboardChannel != kUnsetChannel && !identity.empty();
    tutil::NetworkBuffer fields(kSettingsFieldsLength);
    fields.Write(kSettingsFlagsPrefix.data(), kSettingsFlagsPrefix.size());
    fields << static_cast<tutil::ui8>(0x00) << static_cast<tutil::ui8>(keyboardLinkEnabled ? 0x01 : 0x00);
    if (keyboardChannelsUnknown || identity.empty()) {
        fields.Write(kUnknownKeyboardLinkToken.data(), kUnknownKeyboardLinkToken.size());
    } else {
        fields.Write(identity.data(), identity.size());
    }
    return bytesFromBuffer(fields);
}

Bytes makeSettingsPayload(const ProtocolIdentity& identity, std::uint32_t localChannel, std::uint32_t settingsCounter, std::uint32_t localKeyboardChannel,
                          std::uint32_t peerKeyboardChannel) {
    Bytes payload = makeSettingsPayloadPrefix(identity, localChannel, settingsCounter);
    payload.append(makeSettingsFields(identity, localKeyboardChannel, peerKeyboardChannel));
    return payload;
}

bool readSettingsString(const Bytes& payload, int* cursor, std::string* value) {
    if (*cursor < 0 || static_cast<std::size_t>(*cursor) >= payload.size())
        return false;
    int lengthBytes = 0;
    const auto length = readEncodedSizeT(payload, *cursor, &lengthBytes);
    if (lengthBytes <= 0 || length > 64)
        return false;
    const auto start = static_cast<std::size_t>(*cursor) + lengthBytes;
    if (start > payload.size() || length > payload.size() - start)
        return false;
    value->assign(payload.data() + start, static_cast<std::size_t>(length));
    *cursor = static_cast<int>(start + length);
    return true;
}

bool parseSettingsPayloadHeader(const ProtocolIdentity& context, const Bytes& payload, SettingsPayloadHeader* header) {
    if (!header)
        return false;
    const auto& identity = context.device;
    if (payload.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
        payload.size() < identity.size() + 8 || payload.substr(0, identity.size()) != identity)
        return false;

    try {
        tutil::TenantReadBuffer reader(tutil::NetworkEndian, payload.data() + identity.size(),
                                       payload.size() - identity.size());
        reader >> header->channel >> header->settingsCounter;
        header->rowsOffset = static_cast<int>(identity.size() + reader.GetDataConsumed());
        return readSettingsString(payload, &header->rowsOffset, &header->layout);
    } catch (...) {
        return false;
    }
}

bool isValidSettingsChannel(std::uint32_t channel) {
    return channel <= 8 || channel == kUnsetChannel;
}

bool isRemoveFromFlowRow(const SettingsRow& row) {
    return row.hostName.find("--remove-from-flow") != std::string::npos;
}

bool isEmptySettingsSlot(const SettingsRow& row) {
    return !row.isCompact && row.hostName.empty() && row.keyboardChannel == kUnsetChannel;
}

bool isDeferRemovalRow(const SettingsRow& row) {
    return row.hostName.find("--remove") != std::string::npos;
}

bool isChannelZeroLocalSettingsRow(const SettingsRow& row, const std::string& localHostName) {
    return row.channel == 0 && row.hostName == localHostName;
}

bool isLocalSettingsRow(const SettingsRow& row, const std::string& localHostName) {
    return row.hostName == localHostName;
}

bool isPlaceholderLocalLinkRow(const SettingsRow& row, std::uint32_t localChannel) {
    return !row.isCompact && row.hostName.empty() && row.channel == defaultSettingsKeyboardChannel(localChannel) &&
           row.keyboardChannel == kUnsetChannel;
}

bool isPeerSettingsRow(const SettingsRow& row, const std::string& peerHostName, std::uint32_t peerChannel) {
    return !row.isCompact && row.hostName == peerHostName && row.channel == peerChannel;
}

bool isPeerKeyboardPlaceholderRow(const SettingsRow& row, const std::string& peerHostName) {
    return row.hostName == peerHostName && row.channel != kUnsetChannel && row.keyboardChannel == kUnsetChannel;
}

bool isConfirmedPeerSettingsRow(const SettingsRow& row, const std::string& peerHostName) {
    return !row.isCompact && row.hostName == peerHostName && row.channel != kUnsetChannel;
}

bool rowRequiresDefer(const SettingsRow& row, const std::string& peerHostName) {
    if (row.hostName.empty() || isDeferRemovalRow(row))
        return true;
    if (row.channel == kUnsetChannel)
        return true;
    if (row.keyboardChannel != kUnsetChannel)
        return false;
    return !isPeerKeyboardPlaceholderRow(row, peerHostName);
}

void appendFullSettingsRow(Bytes* payload, const std::string& hostName, bool enabled, std::uint32_t channel,
                           std::uint32_t keyboardChannel) {
    if (!payload)
        return;
    const std::uint32_t rowChannel = flowSlotFromLocalChannel(channel);
    tutil::NetworkBuffer row(sizeof(tutil::ui32) * 2 + tutil::SizeT(hostName.size()).Size() + hostName.size() +
                             sizeof(tutil::ui8));
    row << static_cast<tutil::ui32>(rowChannel) << static_cast<tutil::ui32>(keyboardChannel)
        << tutil::SizeT(hostName.size());
    if (!hostName.empty())
        row.Write(hostName.data(), hostName.size());
    row << static_cast<tutil::ui8>(enabled ? 1 : 0);
    payload->append(bytesFromBuffer(row));
}

bool tryParseFullRow(const Bytes& payload, int rowOffset, SettingsRow* row, int* nextCursor) {
    if (!row || !nextCursor || rowOffset < 0 || static_cast<std::size_t>(rowOffset) > payload.size() ||
        payload.size() - static_cast<std::size_t>(rowOffset) < 9 || rowOffset > INT32_MAX - 9)
        return false;
    tutil::ui32 channel = 0;
    tutil::ui32 keyboardChannel = 0;
    if (!readNetworkPair(payload, rowOffset, &channel, &keyboardChannel))
        return false;
    const bool validChannel = isValidSettingsChannel(channel);
    const bool validKeyboardChannel = isValidSettingsChannel(keyboardChannel);
    if (!validChannel || !validKeyboardChannel)
        return false;

    int enabledOffset = rowOffset + 8;
    if (!readSettingsString(payload, &enabledOffset, &row->hostName))
        return false;
    if (enabledOffset >= static_cast<int>(payload.size()))
        return false;
    const std::uint8_t enabled = static_cast<std::uint8_t>(payload[enabledOffset]);
    if (enabled > 1)
        return false;

    row->channel = channel;
    row->keyboardChannel = keyboardChannel;
    row->enabled = enabled;
    row->isCompact = false;
    *nextCursor = enabledOffset + 1;
    return true;
}

bool parseRowsAtOffset(const Bytes& payload, int startOffset, std::vector<SettingsRow>* parsedRows) {
    if (!parsedRows || startOffset < 0 || startOffset >= static_cast<int>(payload.size()))
        return false;
    std::vector<SettingsRow> candidateRows;
    int cursor = startOffset;
    for (std::size_t i = 0; i < kSettingsPeerCount; ++i) {
        SettingsRow row;
        int nextCursor = cursor;
        if (!tryParseFullRow(payload, cursor, &row, &nextCursor))
            return false;
        candidateRows.push_back(std::move(row));
        cursor = nextCursor;
    }
    if (candidateRows.empty() || cursor != static_cast<int>(payload.size()))
        return false;
    *parsedRows = std::move(candidateRows);
    return true;
}

std::vector<SettingsRow> emptySettingsRows(std::uint32_t localChannel, std::uint32_t peerChannel) {
    // Retain both existing channel namespaces; never serialize a fourth row.
    const std::uint32_t first = std::max(localChannel, peerChannel) == 3 ? 1 : 0;
    if (localChannel < first || localChannel > first + 2 || peerChannel < first || peerChannel > first + 2)
        return {};
    std::vector<SettingsRow> rows;
    for (std::uint32_t channel = first; channel < first + kSettingsPeerCount; ++channel)
        rows.push_back({false, channel, kUnsetChannel, "", 1});
    return rows;
}

bool validSettingsRows(const std::vector<SettingsRow>& rows) {
    if (rows.size() != kSettingsPeerCount)
        return false;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (!isValidSettingsChannel(rows[i].channel) || !isValidSettingsChannel(rows[i].keyboardChannel) ||
            rows[i].hostName.size() > 64 || rows[i].enabled > 1)
            return false;
        for (std::size_t j = 0; j < i; ++j)
            if (rows[i].channel == rows[j].channel)
                return false;
    }
    return true;
}

bool updateSettingsRow(std::vector<SettingsRow>* rows, const std::string& hostName, std::uint32_t channel,
                       std::uint32_t keyboardChannel, bool enabled) {
    // Prefer the existing host row, falling back to its requested channel.
    auto it = std::find_if(rows->begin(), rows->end(), [&](const auto& row) {
        return !hostName.empty() && row.hostName == hostName;
    });
    if (it == rows->end())
        it = std::find_if(rows->begin(), rows->end(), [&](const auto& row) { return row.channel == channel; });
    if (it == rows->end())
        return false;
    *it = {false, channel, keyboardChannel,
           hostName, static_cast<std::uint8_t>(enabled)};
    return true;
}

void appendSettingsRows(Bytes* payload, const std::vector<SettingsRow>& rows) {
    for (const auto& row : rows)
        appendFullSettingsRow(payload, row.hostName, row.enabled != 0, row.channel, row.keyboardChannel);
}

void logSettingsPacket(const std::string& localHostName, std::uint32_t localChannel, std::uint32_t localKeyboardChannel,
                       const std::string& peerHostName, std::uint32_t peerChannel, std::uint32_t peerKeyboardChannel,
                       std::uint32_t settingsCounter, bool peerEnabled, bool localEnabled) {
    logi::log::info(
        "flowproto SettingsPacket localHost=%s localChannel=%u localKeyboardChannel=%u "
        "peerHost=%s peerChannel=%u peerKeyboardChannel=%u counter=%u localEnabled=%u peerEnabled=%u",
        localHostName.c_str(), static_cast<unsigned>(localChannel), static_cast<unsigned>(localKeyboardChannel),
        peerHostName.c_str(), static_cast<unsigned>(peerChannel), static_cast<unsigned>(peerKeyboardChannel),
        static_cast<unsigned>(settingsCounter), localEnabled ? 1u : 0u, peerEnabled ? 1u : 0u);
}

}  // namespace

Bytes makeSettingsBody(const std::string& localHostName, std::uint32_t localChannel, const std::string& peerHostName,
                       std::uint32_t peerChannel, std::uint32_t settingsCounter, bool peerEnabled, bool localEnabled,
                       std::uint32_t localKeyboardChannel, std::uint32_t peerKeyboardChannel) {
    return settingsBodyWithIdentity(legacyProtocolIdentity(),
        {localHostName, localChannel, localKeyboardChannel, peerHostName, peerChannel, peerKeyboardChannel,
         settingsCounter, peerEnabled, localEnabled, {}});
}

Bytes makeSettingsBody(const std::string& localHostName, std::uint32_t localChannel, const std::string& peerHostName,
                       std::uint32_t peerChannel, std::uint32_t settingsCounter, bool peerEnabled, bool localEnabled,
                       std::uint32_t peerKeyboardChannel) {
    return makeSettingsBody(localHostName, localChannel, peerHostName, peerChannel, settingsCounter, peerEnabled,
                            localEnabled, defaultSettingsKeyboardChannel(localChannel), peerKeyboardChannel);
}

Bytes makeRemoveFromFlowSettingsBody(std::uint32_t localChannel, std::uint32_t peerChannel,
                                      std::uint32_t settingsCounter) {
    return removalBodyWithIdentity(legacyProtocolIdentity(), localChannel, peerChannel, settingsCounter);
}

Bytes removalBodyWithIdentity(const ProtocolIdentity& identity, std::uint32_t localChannel,
                                std::uint32_t peerChannel, std::uint32_t settingsCounter) {
    constexpr const char* kRemoveFromFlow = "--remove-from-flow";
    logSettingsPacket(kRemoveFromFlow, localChannel, kUnsetChannel, kRemoveFromFlow, peerChannel, kUnsetChannel,
                      settingsCounter, true, true);

    // Match the Windows Options+ removal SettingsPacket: keyboard linking is
    // disabled, both peer rows carry the removal marker, and unused slots are
    // retained as enabled empty rows. Every row includes both channel fields.
    auto rows = emptySettingsRows(localChannel, peerChannel);
    if (rows.empty() || localChannel == peerChannel)
        return {};
    Bytes payload = makeSettingsPayload(identity, localChannel, settingsCounter, kUnsetChannel, kUnsetChannel);
    for (auto& row : rows)
        if (row.channel == localChannel || row.channel == peerChannel)
            row.hostName = kRemoveFromFlow;
    appendSettingsRows(&payload, rows);
    return makeFarsPacket("SettingsPacket", 1, payload);
}

Bytes makeSettingsBodyFromTemplateRows(const std::vector<SettingsRow>& templateRows, const std::string& localHostName,
                                       std::uint32_t localChannel, std::uint32_t localKeyboardChannel,
                                       const std::string& peerHostName, std::uint32_t peerChannel,
                                       std::uint32_t peerKeyboardChannel, std::uint32_t settingsCounter,
                                       bool peerEnabled, bool localEnabled) {
    return settingsBodyWithIdentity(legacyProtocolIdentity(),
        {localHostName, localChannel, localKeyboardChannel, peerHostName, peerChannel, peerKeyboardChannel,
         settingsCounter, peerEnabled, localEnabled, templateRows});
}

Bytes settingsBodyWithIdentity(const ProtocolIdentity& identity, const SettingsPacket& settings) {
    const auto& [localHostName, localChannel, localKeyboardChannel, peerHostName, peerChannel,
                 peerKeyboardChannel, settingsCounter, peerEnabled, localEnabled, templateRows] = settings;
    logSettingsPacket(localHostName, localChannel, localKeyboardChannel, peerHostName, peerChannel, peerKeyboardChannel,
                      settingsCounter, peerEnabled, localEnabled);

    auto rows = templateRows.empty() ? emptySettingsRows(localChannel, peerHostName.empty() ? localChannel : peerChannel)
                                      : templateRows;
    if (!validSettingsRows(rows) ||
        (!peerHostName.empty() && (localChannel == peerChannel || localHostName == peerHostName)))
        return {};
    if (!updateSettingsRow(&rows, localHostName, localChannel, localKeyboardChannel, localEnabled) ||
        (!peerHostName.empty() && !updateSettingsRow(&rows, peerHostName, peerChannel, peerKeyboardChannel, peerEnabled)) ||
        !validSettingsRows(rows))
        return {};
    Bytes payload = makeSettingsPayload(identity, localChannel, settingsCounter, localKeyboardChannel, peerKeyboardChannel);
    appendSettingsRows(&payload, rows);
    return makeFarsPacket("SettingsPacket", 1, payload);
}

std::uint32_t settingsCounterFromPayload(const Bytes& payload, std::uint32_t fallback) {
    return settingsCounterWithIdentity(legacyProtocolIdentity(), payload).valueOr(fallback);
}

core::Result<std::uint32_t> settingsCounterWithIdentity(const ProtocolIdentity& identity, const Bytes& payload) {
    SettingsPayloadHeader header;
    if (!parseSettingsPayloadHeader(identity, payload, &header))
        return core::Error(core::ErrorCode::Protocol, "invalid Settings header");
    return header.settingsCounter;
}

std::optional<Bytes> parseSettingsKeyboardIdentity(const Bytes& payload) {
    auto parsed = settingsWithIdentity(legacyProtocolIdentity(), payload);
    if (!parsed)
        return std::nullopt;
    return parsed.value().keyboardIdentity;
}

std::vector<SettingsRow> parseSettingsRows(const Bytes& payload) {
    auto parsed = settingsWithIdentity(legacyProtocolIdentity(), payload);
    return parsed ? std::move(parsed.value().rows) : std::vector<SettingsRow>{};
}

core::Result<DecodedSettings> settingsWithIdentity(const ProtocolIdentity& identity, const Bytes& payload) {
    const auto invalid = [] { return core::Error(core::ErrorCode::Protocol, "invalid Settings payload"); };
    SettingsPayloadHeader header;
    if (!parseSettingsPayloadHeader(identity, payload, &header))
        return invalid();
    if (payload.size() - static_cast<std::size_t>(header.rowsOffset) < kSettingsFieldsLength)
        return invalid();
    for (int flag = 0; flag < 6; ++flag)
        if (byteAt(payload, header.rowsOffset + flag) > 1)
            return invalid();
    std::vector<SettingsRow> rows;
    if (!parseRowsAtOffset(payload, header.rowsOffset + kSettingsFieldsLength, &rows))
        return invalid();
    DecodedSettings decoded;
    decoded.counter = header.settingsCounter;
    decoded.rows = std::move(rows);
    auto keyboard = payload.substr(static_cast<std::size_t>(header.rowsOffset) + 6, 8);
    if (readU32BeAt(keyboard, 0) != kUnsetChannel && readU32BeAt(keyboard, 4) != kUnsetChannel)
        decoded.keyboardIdentity = std::move(keyboard);
    return decoded;
}

SettingsReplyPlan analyzeSettingsReplyPlan(const std::vector<SettingsRow>& rows, const std::string& localHostName,
                                           std::uint32_t localChannel, const std::string& peerHostName,
                                           std::uint32_t peerChannel) {
    SettingsReplyPlan plan;
    plan.localChannel = FlowChannelId(localChannel);
    plan.localKeyboardChannel = KeyboardChannelId(defaultSettingsKeyboardChannel(localChannel));
    plan.peerChannel = FlowChannelId(peerChannel);
    plan.peerKeyboardChannel = KeyboardChannelId(peerChannel);

    if (rows.empty()) {
        plan.action = SettingsReplyPlan::Action::Defer;
        return plan;
    }

    bool sawRemoveFromFlowRow = false;
    bool sawNonRemoveSemanticRow = false;
    for (const auto& row : rows) {
        if (isRemoveFromFlowRow(row)) {
            sawRemoveFromFlowRow = true;
            continue;
        }
        // Windows removal SettingsPackets can retain a blank, unset slot at a
        // different channel than the normal local-link placeholder. It has no
        // host semantics and must not make an otherwise all-removal packet look
        // like an incomplete pairing update.
        if (isChannelZeroLocalSettingsRow(row, localHostName) || isPlaceholderLocalLinkRow(row, localChannel) ||
            isEmptySettingsSlot(row))
            continue;
        sawNonRemoveSemanticRow = true;
    }
    if (sawRemoveFromFlowRow && !sawNonRemoveSemanticRow) {
        plan.action = SettingsReplyPlan::Action::RemoveFromFlow;
        return plan;
    }

    bool sawChannelZeroLocalRow = false;
    bool sawPlaceholderLocalLinkRow = false;
    bool sawVacantFlowSlot = false;
    bool sawPlaceholderPeerRow = false;
    bool sawPeerRow = false;
    std::uint32_t peerKeyboardChannelFromRows = peerChannel;
    for (const auto& row : rows) {
        if (isEmptySettingsSlot(row) && row.channel < 3 && row.channel != localChannel && row.channel != peerChannel)
            sawVacantFlowSlot = true;
        if (isChannelZeroLocalSettingsRow(row, localHostName)) {
            sawChannelZeroLocalRow = true;
            continue;
        }
        if (isPlaceholderLocalLinkRow(row, localChannel) && row.channel != peerChannel) {
            sawPlaceholderLocalLinkRow = true;
            continue;
        }
        if (isPeerSettingsRow(row, peerHostName, peerChannel)) {
            sawPeerRow = true;
            if (row.keyboardChannel == kUnsetChannel)
                sawPlaceholderPeerRow = true;
            else
                peerKeyboardChannelFromRows = row.keyboardChannel;
        }
    }
    // Windows can leave either of the other Flow slots vacant. In particular,
    // channels 0/1 may be occupied with an empty channel 2, not a placeholder at
    // the local keyboard-link channel (1). Require exactly the two expected host
    // rows plus a separate vacant slot before accepting this additional shape.
    const bool hasVacantThirdFlowSlot =
        rows.size() == 3 && localChannel == 0 && peerChannel > 0 && peerChannel < 3 && sawVacantFlowSlot;
    if (sawChannelZeroLocalRow && (sawPlaceholderLocalLinkRow || hasVacantThirdFlowSlot) && sawPeerRow) {
        plan.action = SettingsReplyPlan::Action::Reply;
        plan.peerRowConfirmed = true;
        plan.peerKeyboardChannel = KeyboardChannelId(sawPlaceholderPeerRow ? peerChannel : peerKeyboardChannelFromRows);
        return plan;
    }

    int localRowCount = 0;
    for (const auto& row : rows) {
        // The old heuristic dropped an empty first/channel-zero row entirely.
        // Preserve the occupied-channel 1/2 confirmation path now that decoding
        // correctly retains that vacant slot (see reconciliation fixtures).
        if (isEmptySettingsSlot(row) && row.channel == 0 && localChannel != 0 && peerChannel != 0)
            continue;
        if (rowRequiresDefer(row, peerHostName)) {
            plan.action = SettingsReplyPlan::Action::Defer;
            return plan;
        }
        if (!row.isCompact && isLocalSettingsRow(row, localHostName))
            ++localRowCount;
        if (isLocalSettingsRow(row, localHostName))
            continue;
    }
    plan.duplicateLocalRows = localRowCount > 1;

    for (const auto& row : rows) {
        if (isConfirmedPeerSettingsRow(row, peerHostName)) {
            if (row.channel == peerChannel) {
                plan.peerChannel = FlowChannelId(row.channel);
                plan.peerKeyboardChannel =
                    KeyboardChannelId(row.keyboardChannel == kUnsetChannel ? row.channel : row.keyboardChannel);
            }
            plan.peerRowConfirmed = true;
        }
    }

    plan.action = SettingsReplyPlan::Action::Reply;
    return plan;
}

}  // namespace logi::flow::lib
