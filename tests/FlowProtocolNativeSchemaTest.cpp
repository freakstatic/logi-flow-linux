#include "logi/flow/lib/FlowProtocol.hpp"

#include "fixtures/SettingsCounterEvidence.hpp"

#include <algorithm>
#include <array>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
namespace flow = logi::flow::lib;
using flow::Bytes;

void require(bool condition, const std::string& message) {
    if (!condition)
        throw std::runtime_error(message);
}

// Independent, bounded transcription of the audited Windows payload reader.
// Do not use the production Settings parser or thekogans for these checks.
struct Reader {
    const Bytes& bytes;
    std::size_t cursor = 0;

    unsigned byte() {
        require(cursor < bytes.size(), "native reader underflow");
        return static_cast<unsigned char>(bytes[cursor++]);
    }
    std::uint32_t u32() {
        std::uint32_t value = 0;
        for (int i = 0; i < 4; ++i)
            value = (value << 8) | byte();
        return value;
    }
    std::string string() {
        const unsigned first = byte();
        require(first != 0, "unexpected nine-byte test string length");
        unsigned width = 1;
        while (((first >> (width - 1)) & 1) == 0)
            ++width;
        std::uint64_t value = first;
        for (unsigned i = 1; i < width; ++i)
            value |= std::uint64_t(byte()) << (8 * i);
        const auto length = value >> width;
        require(length <= bytes.size() - cursor, "native string underflow");
        auto result = bytes.substr(cursor, static_cast<std::size_t>(length));
        cursor += length;
        return result;
    }
};

struct NativeSettings {
    std::uint32_t channel, counter;
    std::string layout;
    std::array<unsigned, 6> flags;
    std::uint32_t keyboardId, keyboardSerial;
    std::array<flow::SettingsRow, 3> rows;
};

NativeSettings nativeSettings(const Bytes& payload) {
    Reader reader{payload};
    reader.u32();  // deviceId
    reader.u32();  // serialNumber
    NativeSettings parsed;
    parsed.channel = reader.u32();
    parsed.counter = reader.u32();
    parsed.layout = reader.string();
    for (auto& flag : parsed.flags) {
        flag = reader.byte();
        require(flag <= 1, "invalid native bool");
    }
    parsed.keyboardId = reader.u32();
    parsed.keyboardSerial = reader.u32();
    for (auto& row : parsed.rows) {
        row.channel = reader.u32();
        row.keyboardChannel = reader.u32();
        row.hostName = reader.string();
        row.enabled = reader.byte();
        require(row.enabled <= 1, "invalid row bool");
    }
    require(reader.cursor == payload.size(), "unexpected fourth row or trailing bytes");
    return parsed;
}

Bytes settingsPayload(const Bytes& body) {
    const auto packet = flow::parseFarsPacketResult(body);
    require(bool(packet) && packet.value().klass == "SettingsPacket", "Settings builder failed");
    return packet.value().payload;
}

void testBuilders() {
    for (unsigned local = 0; local <= 3; ++local) {
        for (unsigned peer = 0; peer <= 3; ++peer) {
            if (local == peer || (local == 0 && peer == 3) || (local == 3 && peer == 0))
                continue;
            for (const bool enabled : {false, true}) {
                const auto payload = settingsPayload(
                    flow::makeSettingsBody("linux", local, "windows", peer, 100, enabled, !enabled, 7, 8));
                const auto native = nativeSettings(payload);
                require(native.channel == local && native.counter == 100 && native.layout == "horizontal",
                        "native Settings header changed");
                const unsigned first = std::max(local, peer) == 3 ? 1 : 0;
                for (unsigned i = 0; i < 3; ++i) {
                    const auto& row = native.rows[i];
                    require(row.channel == first + i, "vacant slot/channel ordering lost");
                    if (row.channel == local)
                        require(row.hostName == "linux" && row.keyboardChannel == 7 && row.enabled == !enabled,
                                "local row fields lost");
                    else if (row.channel == peer)
                        require(row.hostName == "windows" && row.keyboardChannel == 8 && row.enabled == enabled,
                                "peer row fields lost");
                    else
                        require(row.hostName.empty() && row.keyboardChannel == 0xffffffffu && row.enabled == 1,
                                "vacant third slot lost");
                }
                const auto removal =
                    nativeSettings(settingsPayload(flow::makeRemoveFromFlowSettingsBody(local, peer, 101)));
                for (const auto& row : removal.rows)
                    require(
                        row.keyboardChannel == 0xffffffffu &&
                            row.hostName == (row.channel == local || row.channel == peer ? "--remove-from-flow" : ""),
                        "removal row fields changed");
            }
        }
        const auto alone =
            nativeSettings(settingsPayload(flow::makeSettingsBody("linux", local, "", local, 1, true, true)));
        unsigned vacant = 0;
        for (const auto& row : alone.rows) {
            vacant += row.hostName.empty();
            if (row.hostName == "linux")
                require(row.keyboardChannel == (local == 0 ? 1 : local), "default keyboard-channel conversion changed");
        }
        require(vacant == 2, "single-host Settings omitted vacant rows");
    }
    require(flow::makeSettingsBody("linux", 0, "windows", 0, 1, true, true).empty(), "conflicting hosts accepted");
    require(flow::makeSettingsBody("linux", 99, "windows", 1, 1, true, true).empty(), "invalid slot accepted");

    // A keyboard can use host index zero even if the mouse uses another slot.
    // Native Settings::GetKeyboardChannel returns this field verbatim to HID++.
    const auto zeroKeyboard =
        nativeSettings(settingsPayload(flow::makeSettingsBody("linux", 1, "windows", 2, 100, true, true, 0, 2)));
    require(zeroKeyboard.flags[5] == 1, "keyboard host index zero disabled keyboard linking");
    require(zeroKeyboard.rows[1].channel == 1 && zeroKeyboard.rows[1].keyboardChannel == 0,
            "keyboard host index zero was replaced with the mouse slot");
    const auto refreshed = nativeSettings(settingsPayload(flow::makeSettingsBodyFromTemplateRows(
        {zeroKeyboard.rows.begin(), zeroKeyboard.rows.end()}, "linux", 1, 0, "windows", 2, 2, 101, true, true)));
    require(refreshed.flags[5] == 1 && refreshed.rows[1].keyboardChannel == 0,
            "template refresh lost the measured zero keyboard index");
}

void testEvidenceAndBounds() {
    const auto check = [](const auto& fixtures) {
        for (const auto& fixture : fixtures) {
            const auto payload = flow::hexToBytes(fixture.payloadHex);
            const auto native = nativeSettings(payload);
            const auto rows = flow::parseSettingsRows(payload);
            require(rows.size() == 3, "native evidence lost rows");
            for (unsigned i = 0; i < 3; ++i)
                require(!rows[i].isCompact && rows[i].channel == native.rows[i].channel &&
                            rows[i].keyboardChannel == native.rows[i].keyboardChannel &&
                            rows[i].hostName == native.rows[i].hostName && rows[i].enabled == native.rows[i].enabled,
                        "production parser differs from native evidence");
            for (std::size_t size = 0; size < payload.size(); ++size)
                require(flow::parseSettingsRows(payload.substr(0, size)).empty(), "truncated Settings accepted");
            require(flow::parseSettingsRows(payload + '\0').empty(), "trailing Settings byte accepted");
        }
    };
    check(settings_evidence::reconciliation);
    check(settings_evidence::increment);
    check(settings_evidence::nonAdjacent);
    const auto settled = flow::parseSettingsRows(flow::hexToBytes(settings_evidence::reconciliation.back().payloadHex));
    const auto plan = flow::analyzeSettingsReplyPlan(settled, "DESKTOP-BHSEAP9", 1, "dinm1H85271XBC", 2);
    require(plan.action == flow::SettingsReplyPlan::Action::Reply && plan.peerRowConfirmed,
            "retaining the vacant channel-zero row broke occupied-channel confirmation");
    auto payload = flow::hexToBytes(settings_evidence::increment[0].payloadHex);
    Reader header{payload, 16};
    header.string();
    payload[header.cursor] = 2;
    require(flow::parseSettingsRows(payload).empty(), "invalid Settings flag accepted");
    payload = flow::hexToBytes(settings_evidence::increment[0].payloadHex);
    payload[header.cursor + 14 + 8] = static_cast<char>(0xff);
    require(flow::parseSettingsRows(payload).empty(), "oversized hostname accepted");
    payload = flow::hexToBytes(settings_evidence::increment[0].payloadHex);
    payload.replace(16, 1, flow::hexToBytes("00ffffffffffffffff"));
    require(flow::parseSettingsRows(payload).empty(), "unbounded layout length accepted");
}

void testTemplates() {
    auto rows = flow::parseSettingsRows(flow::hexToBytes(settings_evidence::increment[0].payloadHex));
    require(rows[0].keyboardChannel == 0xffffffffu, "first-row sentinel discarded");
    const auto originalFirst = rows[0];
    const auto native = nativeSettings(settingsPayload(
        flow::makeSettingsBodyFromTemplateRows(rows, "DESKTOP-BHSEAP9", 1, 1, "third-host", 2, 2, 102, true, true)));
    require(native.rows[0].keyboardChannel == originalFirst.keyboardChannel &&
                native.rows[0].hostName == originalFirst.hostName,
            "unmodified first row not preserved");
    for (const auto keyboard : {0u, 7u, 0xffffffffu}) {
        rows[0].keyboardChannel = keyboard;
        rows[0].enabled = 0;
        rows[0].isCompact = true;  // Legacy source input must still serialize a full row.
        const auto preserved = nativeSettings(settingsPayload(flow::makeSettingsBodyFromTemplateRows(
            rows, "DESKTOP-BHSEAP9", 1, 1, "third-host", 2, 2, 102, true, true)));
        require(preserved.rows[0].keyboardChannel == keyboard && preserved.rows[0].enabled == 0,
                "untouched template row was normalized or compacted");
    }
    // Empty template is the existing inbound-unparsed fallback, not zero rows.
    nativeSettings(
        settingsPayload(flow::makeSettingsBodyFromTemplateRows({}, "linux", 0, 1, "windows", 1, 1, 103, true, true)));
    rows.push_back({false, 3, 3, "fourth-host", 1});
    require(flow::makeSettingsBodyFromTemplateRows(rows, "linux", 0, 1, "windows", 1, 1, 1, true, true).empty(),
            "four-row template serialized");
    std::string error;
    require(flow::makeSettingsDeviceDataFrameFromTemplateRows(rows, "linux", 0, 1, "windows", 1, 1, 1, true, true,
                                                              Bytes(32, 'B'), Bytes(32, 'K'), {}, Bytes(32, 'I'),
                                                              Bytes(32, 'S'), &error)
                    .empty() &&
                !error.empty(),
            "invalid template wrapped into an encrypted frame");
    rows.pop_back();
    rows[2].channel = rows[1].channel;
    require(flow::makeSettingsBodyFromTemplateRows(rows, "linux", 0, 1, "windows", 1, 1, 1, true, true).empty(),
            "duplicate row channels accepted");
}

void testHeartbeat() {
    const auto packet =
        flow::parseFarsPacketResult(flow::buildHeartbeatBody(0x0102030405060708LL, 0x1112131415161718LL));
    require(bool(packet) && packet.value().klass == "HeartbeatPacket" &&
                packet.value().payload == flow::hexToBytes("01020304050607081112131415161718"),
            "heartbeat is not two big-endian i64s");
    const auto negative = flow::parseFarsPacketResult(flow::buildHeartbeatBody(-1, 0));
    require(bool(negative) && negative.value().payload == flow::hexToBytes("ffffffffffffffff0000000000000000"),
            "heartbeat signed timestamp encoding changed");
    std::string error;
    const auto wire =
        flow::makeHeartbeatFrame(0x0102030405060708LL, 0x1112131415161718LL, Bytes(32, 'I'), Bytes(32, 'K'), &error);
    flow::Frame frame;
    Bytes plaintext;
    require(
        flow::parseMarconiFrame(wire, &frame, &error) && flow::decryptAesGcm(frame, Bytes(32, 'K'), &plaintext, &error),
        "heartbeat frame failed");
    const auto offset = flow::plaintextPacketOffset(plaintext);
    require(offset && plaintext.substr(*offset) == flow::buildHeartbeatBody(0x0102030405060708LL, 0x1112131415161718LL),
            "encrypted heartbeat payload changed");
}

void testOwnerPayload() {
    const Bytes native = flow::hexToBytes("0100156465736b746f702d706302");
    auto parsed = flow::parseSetOwnerPayloadResult(native);
    require(bool(parsed) && parsed.value().previousHostName.empty() && parsed.value().previousOs == 0 &&
                parsed.value().currentHostName == "desktop-pc" && parsed.value().currentOs == 2,
            "native SetOwner previous/current fields changed");
    const auto body = flow::makeSetOwnerBody("desktop-pc");
    const auto packet = flow::parseFarsPacketResult(body);
    require(bool(packet) && packet.value().klass == "SetOwnerPacket" && packet.value().payload == native &&
                bool(flow::parseSetOwnerPayloadResult(packet.value().payload)),
            "SetOwner builder no longer matches its bounded native parser");
    const auto transition =
        flow::parseFarsPacketResult(flow::makeSetOwnerBody(flow::SetOwnerPayload{"windows", 1, "linux", 2}));
    require(transition && transition.value().payload == flow::hexToBytes("0f77696e646f7773010b6c696e757802"),
            "SetOwner previous/current hostname or OS field order differs from native schema");
    require(flow::makeSetOwnerBody(flow::SetOwnerPayload{"", 0, std::string(1025, 'h'), 2}).empty(),
            "SetOwner builder accepted oversized host");
    require(!flow::parseSetOwnerPayloadResult(native + "x"), "SetOwner trailing bytes accepted");
    Bytes osBytes = native;
    osBytes[1] = 2;
    osBytes.back() = '\xff';
    auto otherOs = flow::parseSetOwnerPayloadResult(osBytes);
    require(bool(otherOs) && otherOs.value().previousOs == 2 && otherOs.value().currentOs == 255,
            "SetOwner OS bytes incorrectly treated as booleans");
    require(!flow::parseSetOwnerPayloadResult(Bytes("\0\xff\xff\xff\xff\xff\xff\xff\xff\xff", 10)),
            "unbounded SetOwner host accepted");
}
}  // namespace

int main() {
    try {
        flow::setConfiguredDeviceIdentity(flow::hexToBytes("0006b0234c477493"));
        flow::setConfiguredKeyboardIdentity(flow::hexToBytes("0006b35b42c45736"));  // Explicit historical fixture.
        testBuilders();
        testEvidenceAndBounds();
        testTemplates();
        testHeartbeat();
        testOwnerPayload();
        std::cout << "native schema regression tests passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
