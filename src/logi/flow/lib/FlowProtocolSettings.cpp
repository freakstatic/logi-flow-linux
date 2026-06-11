#include "logi/flow/lib/FlowProtocolInternal.hpp"

#include "core/Log.hpp"
#include "thekogans/util/Buffer.h"

#include <algorithm>
#include <array>
#include <cctype>

namespace logi::flow::lib {
namespace tutil = thekogans::util;

namespace {

constexpr std::string_view kSettingsLayout = "horizontal";
constexpr int kPreferredCompactSettingsStateBlobLength = 22;
constexpr int kMinCompactSettingsStateBlobLength = 20;
constexpr int kMaxCompactSettingsStateBlobLength = 28;
constexpr std::array<tutil::ui8, 4> kSettingsStateBlobPrefix = {0x01, 0x00, 0x01, 0x01};
constexpr std::array<tutil::ui8, 8> kKnownKeyboardLinkToken = {0x00, 0x06, 0xb3, 0x5b, 0x42, 0xc4, 0x57, 0x36};
constexpr std::array<tutil::ui8, 8> kUnknownKeyboardLinkToken = {0xff, 0xff, 0xff, 0xff,
                                                                  0xff, 0xff, 0xff, 0xff};
constexpr std::array<tutil::ui8, 4> kZeroStateWord = {0x00, 0x00, 0x00, 0x00};
constexpr std::array<tutil::ui8, 4> kUnsetStateWord = {0xff, 0xff, 0xff, 0xff};

struct SettingsPayloadHeader {
    std::uint32_t channel = 0;
    std::uint32_t settingsCounter = 0;
    std::string layout;
    int rowsOffset = 0;
};

Bytes bytesFromBuffer(const tutil::Buffer& buffer) {
    return Bytes(reinterpret_cast<const char*>(buffer.GetReadPtr()), buffer.GetDataAvailableForReading());
}

template <typename T>
std::optional<T> readNetworkValue(const Bytes& data, int offset) noexcept {
    if (offset < 0 || offset + static_cast<int>(sizeof(T)) > static_cast<int>(data.size()))
        return std::nullopt;
    try {
        tutil::TenantReadBuffer reader(
            tutil::NetworkEndian,
            const_cast<char*>(data.data() + static_cast<std::size_t>(offset)),
            sizeof(T));
        T value{};
        reader >> value;
        return value;
    } catch (...) {
        return std::nullopt;
    }
}

template <typename T1, typename T2>
bool readNetworkPair(const Bytes& data, int offset, T1* first, T2* second) noexcept {
    if (!first || !second || offset < 0 ||
        offset + static_cast<int>(sizeof(T1) + sizeof(T2)) > static_cast<int>(data.size())) {
        return false;
    }
    try {
        tutil::TenantReadBuffer reader(
            tutil::NetworkEndian,
            const_cast<char*>(data.data() + static_cast<std::size_t>(offset)),
            sizeof(T1) + sizeof(T2));
        reader >> *first >> *second;
        return true;
    } catch (...) {
        return false;
    }
}

Bytes makeSettingsPayloadPrefix(std::uint32_t localChannel, std::uint32_t settingsCounter) {
    static const std::string layout(kSettingsLayout);
    tutil::NetworkBuffer payload(deviceIdentity().size() + sizeof(tutil::ui32) + sizeof(tutil::ui32) +
                                 tutil::Serializer::Size(layout));
    payload.Write(deviceIdentity().data(), deviceIdentity().size());
    payload << static_cast<tutil::ui32>(flowSlotFromLocalChannel(localChannel))
            << static_cast<tutil::ui32>(settingsCounter) << layout;
    return bytesFromBuffer(payload);
}

Bytes makeSettingsStateBlob(std::uint32_t localKeyboardChannel, std::uint32_t peerKeyboardChannel) {
    // Captures show a fixed 22-byte state blob:
    //   prefix[4] + reserved[1] + keyboardLinkEnabled[1] +
    //   linkToken[8] + reservedWord[4] + tailWord[4]
    // When keyboard channels are unknown, the token/tail words use the
    // all-0xff placeholder values. Otherwise the token is fixed and the
    // trailing words are zeroed.
    const bool keyboardChannelsUnknown = localKeyboardChannel == kUnsetChannel && peerKeyboardChannel == kUnsetChannel;
    const bool keyboardLinkEnabled = localKeyboardChannel != 0 && localKeyboardChannel != kUnsetChannel;
    tutil::NetworkBuffer blob(kPreferredCompactSettingsStateBlobLength);
    blob.Write(kSettingsStateBlobPrefix.data(), kSettingsStateBlobPrefix.size());
    blob << static_cast<tutil::ui8>(0x00) << static_cast<tutil::ui8>(keyboardLinkEnabled ? 0x01 : 0x00);
    if (keyboardChannelsUnknown) {
        blob.Write(kUnknownKeyboardLinkToken.data(), kUnknownKeyboardLinkToken.size());
        blob.Write(kZeroStateWord.data(), kZeroStateWord.size());
        blob.Write(kUnsetStateWord.data(), kUnsetStateWord.size());
    } else {
        blob.Write(kKnownKeyboardLinkToken.data(), kKnownKeyboardLinkToken.size());
        blob.Write(kZeroStateWord.data(), kZeroStateWord.size());
        blob.Write(kZeroStateWord.data(), kZeroStateWord.size());
    }
    return bytesFromBuffer(blob);
}

Bytes makeSettingsPayload(std::uint32_t localChannel, std::uint32_t settingsCounter,
                          std::uint32_t localKeyboardChannel, std::uint32_t peerKeyboardChannel) {
    Bytes payload = makeSettingsPayloadPrefix(localChannel, settingsCounter);
    payload.append(makeSettingsStateBlob(localKeyboardChannel, peerKeyboardChannel));
    return payload;
}

bool parseSettingsPayloadHeader(const Bytes& payload, SettingsPayloadHeader* header) {
    if (!header)
        return false;
    const auto identity = deviceIdentity();
    if (payload.size() < identity.size() + 8 || payload.substr(0, identity.size()) != identity)
        return false;

    try {
        tutil::TenantReadBuffer reader(tutil::NetworkEndian, payload.data() + identity.size(),
                                       payload.size() - identity.size());
        reader >> header->channel >> header->settingsCounter >> header->layout;
        header->rowsOffset = static_cast<int>(identity.size() + reader.GetDataConsumed());
        return true;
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

bool isDeferRemovalRow(const SettingsRow& row) {
    return row.hostName.find("--remove") != std::string::npos;
}

bool isCompactLocalSettingsRow(const SettingsRow& row, const std::string& localHostName) {
    return row.isCompact && row.hostName == localHostName;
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

void appendCompactSettingsRow(Bytes* payload, const std::string& hostName, bool enabled) {
    if (!payload)
        return;
    tutil::NetworkBuffer row(tutil::SizeT(hostName.size()).Size() + hostName.size() + sizeof(tutil::ui8));
    row << tutil::SizeT(hostName.size());
    if (!hostName.empty())
        row.Write(hostName.data(), hostName.size());
    row << static_cast<tutil::ui8>(enabled ? 1 : 0);
    payload->append(bytesFromBuffer(row));
}

void appendFullSettingsRow(Bytes* payload, const std::string& hostName, bool enabled, std::uint32_t channel,
                           std::uint32_t keyboardChannel) {
    if (!payload)
        return;
    const std::uint32_t rowChannel = flowSlotFromLocalChannel(channel);
    if (keyboardChannel == 0)
        keyboardChannel = rowChannel;
    tutil::NetworkBuffer row(sizeof(tutil::ui32) * 2 + tutil::SizeT(hostName.size()).Size() + hostName.size() +
                             sizeof(tutil::ui8));
    row << static_cast<tutil::ui32>(rowChannel) << static_cast<tutil::ui32>(keyboardChannel)
        << tutil::SizeT(hostName.size());
    if (!hostName.empty())
        row.Write(hostName.data(), hostName.size());
    row << static_cast<tutil::ui8>(enabled ? 1 : 0);
    payload->append(bytesFromBuffer(row));
}

bool hostLooksReasonable(const Bytes& payload, int hostOffset, std::uint64_t hostLengthValue) {
    if (hostOffset < 0 || hostLengthValue == 0 || hostLengthValue > 64)
        return false;
    const auto offset = static_cast<std::size_t>(hostOffset);
    if (offset > payload.size() || hostLengthValue > payload.size() - offset)
        return false;

    const auto hostLength = static_cast<std::size_t>(hostLengthValue);
    for (std::size_t i = 0; i < hostLength; ++i) {
        const unsigned char c = byteAt(payload, offset + i);
        if (!(std::isalnum(c) || c == '-' || c == '_' || c == '.'))
            return false;
    }
    return true;
}

bool tryParseFullRow(const Bytes& payload, int rowOffset, SettingsRow* row, int* nextCursor) {
    if (!row || !nextCursor || rowOffset + 9 > static_cast<int>(payload.size()))
        return false;
    tutil::ui32 channel = 0;
    tutil::ui32 keyboardChannel = 0;
    if (!readNetworkPair(payload, rowOffset, &channel, &keyboardChannel))
        return false;
    const bool validChannel = isValidSettingsChannel(channel);
    const bool validKeyboardChannel = isValidSettingsChannel(keyboardChannel);
    if (!validChannel || !validKeyboardChannel)
        return false;

    int hostLengthBytes = 0;
    const auto hostLengthValue = readEncodedSizeT(payload, rowOffset + 8, &hostLengthBytes);
    const int hostOffset = rowOffset + 8 + hostLengthBytes;
    if (hostLengthBytes <= 0)
        return false;
    const bool emptyHost = hostLengthValue == 0;
    if (!emptyHost && !hostLooksReasonable(payload, hostOffset, hostLengthValue))
        return false;

    const int enabledOffset = hostOffset + static_cast<int>(hostLengthValue);
    if (enabledOffset >= static_cast<int>(payload.size()))
        return false;
    const std::uint8_t enabled = static_cast<std::uint8_t>(payload[enabledOffset]);
    if (enabled > 1)
        return false;

    row->channel = channel;
    row->keyboardChannel = keyboardChannel;
    row->enabled = enabled;
    if (emptyHost) {
        row->hostName.clear();
    } else {
        row->hostName.assign(payload.data() + hostOffset, payload.data() + hostOffset + hostLengthValue);
    }
    *nextCursor = enabledOffset + 1;
    return true;
}

bool tryParseCompactZeroRow(const Bytes& payload, int rowOffset, SettingsRow* row, int* nextCursor) {
    if (!row || !nextCursor || rowOffset >= static_cast<int>(payload.size()))
        return false;
    int hostLengthBytes = 0;
    const auto hostLengthValue = readEncodedSizeT(payload, rowOffset, &hostLengthBytes);
    const int hostOffset = rowOffset + hostLengthBytes;
    if (hostLengthBytes <= 0 || !hostLooksReasonable(payload, hostOffset, hostLengthValue))
        return false;

    const int enabledOffset = hostOffset + static_cast<int>(hostLengthValue);
    if (enabledOffset >= static_cast<int>(payload.size()))
        return false;
    const std::uint8_t enabled = static_cast<std::uint8_t>(payload[enabledOffset]);
    if (enabled > 1)
        return false;

    row->channel = 0;
    row->keyboardChannel = 0;
    row->hostName.assign(payload.data() + hostOffset, payload.data() + hostOffset + hostLengthValue);
    row->enabled = enabled;
    row->isCompact = true;
    *nextCursor = enabledOffset + 1;
    return true;
}

bool tryParseCompactPeerRow(const Bytes& payload, int rowOffset, SettingsRow* row, int* nextCursor) {
    if (!row || !nextCursor || rowOffset + 5 > static_cast<int>(payload.size()))
        return false;
    const auto channel = readNetworkValue<tutil::ui32>(payload, rowOffset);
    if (!channel.has_value())
        return false;
    const bool validChannel = isValidSettingsChannel(channel.value());
    if (!validChannel)
        return false;

    int hostLengthBytes = 0;
    const auto hostLengthValue = readEncodedSizeT(payload, rowOffset + 4, &hostLengthBytes);
    const int hostOffset = rowOffset + 4 + hostLengthBytes;
    if (hostLengthBytes <= 0 || !hostLooksReasonable(payload, hostOffset, hostLengthValue))
        return false;

    const int enabledOffset = hostOffset + static_cast<int>(hostLengthValue);
    if (enabledOffset >= static_cast<int>(payload.size()))
        return false;
    const std::uint8_t enabled = static_cast<std::uint8_t>(payload[enabledOffset]);
    if (enabled > 1)
        return false;

    row->channel = channel.value();
    row->keyboardChannel = channel.value();
    row->hostName.assign(payload.data() + hostOffset, payload.data() + hostOffset + hostLengthValue);
    row->enabled = enabled;
    row->isCompact = true;
    *nextCursor = enabledOffset + 1;
    return true;
}

bool parseRowsAtOffset(const Bytes& payload, int startOffset, std::vector<SettingsRow>* parsedRows) {
    if (!parsedRows || startOffset < 0 || startOffset >= static_cast<int>(payload.size()))
        return false;
    std::vector<SettingsRow> candidateRows;
    int cursor = startOffset;
    while (cursor < static_cast<int>(payload.size())) {
        SettingsRow row;
        int nextCursor = cursor;
        if (tryParseFullRow(payload, cursor, &row, &nextCursor) ||
            tryParseCompactZeroRow(payload, cursor, &row, &nextCursor) ||
            tryParseCompactPeerRow(payload, cursor, &row, &nextCursor)) {
            if (!row.hostName.empty() || !row.isCompact)
                candidateRows.push_back(row);
            cursor = nextCursor;
            continue;
        }
        if (cursor + 2 <= static_cast<int>(payload.size()) &&
            payload.substr(static_cast<std::size_t>(cursor), 2) == hexToBytes("0101")) {
            cursor += 2;
            continue;
        }
        break;
    }
    if (candidateRows.empty() || cursor != static_cast<int>(payload.size()))
        return false;
    *parsedRows = std::move(candidateRows);
    return true;
}

std::vector<SettingsRow> findBestSettingsRows(const Bytes& payload, int rowsBaseOffset) {
    std::vector<SettingsRow> rows;
    std::vector<SettingsRow> bestRows;
    if (parseRowsAtOffset(payload, rowsBaseOffset + kPreferredCompactSettingsStateBlobLength, &bestRows))
        rows = bestRows;

    for (int blobLength = kMinCompactSettingsStateBlobLength; blobLength <= kMaxCompactSettingsStateBlobLength;
         ++blobLength) {
        if (blobLength == kPreferredCompactSettingsStateBlobLength)
            continue;
        std::vector<SettingsRow> candidateRows;
        if (!parseRowsAtOffset(payload, rowsBaseOffset + blobLength, &candidateRows))
            continue;
        if (candidateRows.size() > rows.size())
            rows = std::move(candidateRows);
    }
    return rows;
}

void logSettingsPacket(const std::string& localHostName, std::uint32_t localChannel, std::uint32_t localKeyboardChannel,
                       const std::string& peerHostName, std::uint32_t peerChannel,
                       std::uint32_t peerKeyboardChannel, std::uint32_t settingsCounter, bool peerEnabled,
                       bool localEnabled) {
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
    logSettingsPacket(localHostName, localChannel, localKeyboardChannel, peerHostName, peerChannel,
                      peerKeyboardChannel, settingsCounter, peerEnabled, localEnabled);

    const bool includePeerRow = !peerHostName.empty();
    Bytes payload = makeSettingsPayload(localChannel, settingsCounter, localKeyboardChannel, peerKeyboardChannel);

    if (localChannel == 0) {
        appendCompactSettingsRow(&payload, localHostName, localEnabled);
        if (includePeerRow) {
            for (std::uint32_t gapChannel = 1; gapChannel < peerChannel; ++gapChannel)
                appendFullSettingsRow(&payload, "", true, gapChannel, kUnsetChannel);
            appendFullSettingsRow(&payload, peerHostName, peerEnabled, peerChannel, peerKeyboardChannel);
        }
    } else {
        appendFullSettingsRow(&payload, localHostName, localEnabled, localChannel, localKeyboardChannel);
        if (includePeerRow)
            appendFullSettingsRow(&payload, peerHostName, peerEnabled, peerChannel, peerKeyboardChannel);
    }

    return makeFarsPacket("SettingsPacket", 1, payload);
}

Bytes makeSettingsBody(const std::string& localHostName, std::uint32_t localChannel, const std::string& peerHostName,
                       std::uint32_t peerChannel, std::uint32_t settingsCounter, bool peerEnabled, bool localEnabled,
                       std::uint32_t peerKeyboardChannel) {
    return makeSettingsBody(localHostName, localChannel, peerHostName, peerChannel, settingsCounter, peerEnabled,
                            localEnabled, defaultSettingsKeyboardChannel(localChannel), peerKeyboardChannel);
}

Bytes makeSettingsBodyFromTemplateRows(const std::vector<SettingsRow>& templateRows, const std::string& localHostName,
                                       std::uint32_t localChannel, std::uint32_t localKeyboardChannel,
                                       const std::string& peerHostName, std::uint32_t peerChannel,
                                       std::uint32_t peerKeyboardChannel, std::uint32_t settingsCounter,
                                       bool peerEnabled, bool localEnabled) {
    logSettingsPacket(localHostName, localChannel, localKeyboardChannel, peerHostName, peerChannel,
                      peerKeyboardChannel, settingsCounter, peerEnabled, localEnabled);

    const bool includePeerRow = !peerHostName.empty();
    Bytes payload = makeSettingsPayload(localChannel, settingsCounter, localKeyboardChannel, peerKeyboardChannel);

    bool wroteLocalCompactRow = false;
    bool wroteLocalFullRow = false;
    bool wrotePeerRow = false;
    for (const auto& row : templateRows) {
        if (row.isCompact) {
            if (row.hostName == localHostName) {
                appendCompactSettingsRow(&payload, localHostName, localEnabled);
                wroteLocalCompactRow = true;
            } else if (row.hostName == peerHostName) {
                appendCompactSettingsRow(&payload, peerHostName, peerEnabled);
            } else {
                appendCompactSettingsRow(&payload, row.hostName, row.enabled != 0);
            }
            continue;
        }

        if (row.channel == localChannel || (!row.hostName.empty() && row.hostName == localHostName)) {
            appendFullSettingsRow(&payload, localHostName, localEnabled, localChannel, localKeyboardChannel);
            wroteLocalFullRow = true;
            continue;
        }
        if (row.channel == peerChannel || (!row.hostName.empty() && row.hostName == peerHostName)) {
            appendFullSettingsRow(&payload, peerHostName, peerEnabled, peerChannel, peerKeyboardChannel);
            wrotePeerRow = true;
            continue;
        }

        appendFullSettingsRow(&payload, row.hostName, row.enabled != 0, row.channel, row.keyboardChannel);
    }

    if (!wroteLocalCompactRow && !wroteLocalFullRow) {
        if (localChannel == 0)
            appendCompactSettingsRow(&payload, localHostName, localEnabled);
        else
            appendFullSettingsRow(&payload, localHostName, localEnabled, localChannel, localKeyboardChannel);
    }
    if (includePeerRow && !wrotePeerRow)
        appendFullSettingsRow(&payload, peerHostName, peerEnabled, peerChannel, peerKeyboardChannel);

    return makeFarsPacket("SettingsPacket", 1, payload);
}

std::uint32_t settingsCounterFromPayload(const Bytes& payload, std::uint32_t fallback) {
    SettingsPayloadHeader header;
    if (!parseSettingsPayloadHeader(payload, &header))
        return fallback;
    return header.settingsCounter;
}

std::vector<SettingsRow> parseSettingsRows(const Bytes& payload) {
    SettingsPayloadHeader header;
    if (!parseSettingsPayloadHeader(payload, &header))
        return {};
    return findBestSettingsRows(payload, header.rowsOffset);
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
        if (isCompactLocalSettingsRow(row, localHostName) || isPlaceholderLocalLinkRow(row, localChannel))
            continue;
        sawNonRemoveSemanticRow = true;
    }
    if (sawRemoveFromFlowRow && !sawNonRemoveSemanticRow) {
        plan.action = SettingsReplyPlan::Action::RemoveFromFlow;
        return plan;
    }

    bool sawCompactLocalRow = false;
    bool sawPlaceholderLocalLinkRow = false;
    bool sawPlaceholderPeerRow = false;
    bool sawPeerRow = false;
    std::uint32_t peerKeyboardChannelFromRows = peerChannel;
    for (const auto& row : rows) {
        if (isCompactLocalSettingsRow(row, localHostName)) {
            sawCompactLocalRow = true;
            continue;
        }
        if (isPlaceholderLocalLinkRow(row, localChannel)) {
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
    if (sawCompactLocalRow && sawPlaceholderLocalLinkRow && sawPeerRow) {
        plan.action = SettingsReplyPlan::Action::Reply;
        plan.peerRowConfirmed = true;
        plan.peerKeyboardChannel = KeyboardChannelId(sawPlaceholderPeerRow ? peerChannel : peerKeyboardChannelFromRows);
        return plan;
    }

    int localRowCount = 0;
    for (const auto& row : rows) {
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
