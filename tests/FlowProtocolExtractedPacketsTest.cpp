#include "logi/flow/lib/FlowProtocol.hpp"
#include "logi/flow/lib/ClipboardInflate.hpp"
#include "logi/flow/lib/PlaintextPacket.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <regex>
#include <string>
#include <tuple>
#include <vector>

namespace {

namespace flow = logi::flow::lib;
using flow::Bytes;
using flow::Frame;

struct SummaryEntry {
    int frame = 0;
    int plaintextLength = 0;
    int packetOffset = -1;
    std::string packetClass;
    std::filesystem::path plaintextPath;
};

struct ExpectedSettingsRow {
    bool isCompact = false;
    std::uint32_t channel = 0;
    std::uint32_t keyboardChannel = 0;
    std::string hostName;
    std::uint8_t enabled = 0;
};

struct ScopedConfiguredDeviceIdentity {
    explicit ScopedConfiguredDeviceIdentity(const Bytes& identity) { flow::setConfiguredDeviceIdentity(identity); }
    ~ScopedConfiguredDeviceIdentity() { flow::clearConfiguredDeviceIdentity(); }
};

std::string readFileText(const std::filesystem::path& path) {
    std::ifstream in(path);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

Bytes readFileBytes(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::optional<std::string> stringField(std::string_view object, std::string_view name) {
    const std::regex pattern("\"" + std::string(name) + "\"\\s*:\\s*\"([^\"]*)\"");
    std::match_results<std::string_view::const_iterator> match;
    if (!std::regex_search(object.begin(), object.end(), match, pattern))
        return std::nullopt;
    return std::string(match[1].first, match[1].second);
}

std::optional<int> intField(std::string_view object, std::string_view name) {
    const std::regex pattern("\"" + std::string(name) + "\"\\s*:\\s*(-?\\d+)");
    std::match_results<std::string_view::const_iterator> match;
    if (!std::regex_search(object.begin(), object.end(), match, pattern))
        return std::nullopt;
    return std::stoi(std::string(match[1].first, match[1].second));
}

bool boolField(std::string_view object, std::string_view name) {
    const std::regex pattern("\"" + std::string(name) + "\"\\s*:\\s*true");
    return std::regex_search(object.begin(), object.end(), pattern);
}

std::filesystem::path normalizedRelativePath(std::string value) {
    for (char& c : value) {
        if (c == '\\')
            c = '/';
    }
    return std::filesystem::path(value);
}

std::filesystem::path resolveExtractedRoot() {
    namespace fs = std::filesystem;
    const fs::path configuredRoot = LOGI_EXTRACTED_ROOT;
    for (const fs::path& candidate : {configuredRoot, configuredRoot / "ReverseEngineering"}) {
        if (fs::exists(candidate / "decrypted/flow172_to_27_actions_20260525_1631/summary.json"))
            return candidate;
    }
    return configuredRoot;
}

std::vector<SummaryEntry> loadSummary(const std::filesystem::path& summaryPath) {
    const std::string summary = readFileText(summaryPath);
    std::vector<SummaryEntry> entries;

    std::size_t cursor = 0;
    while ((cursor = summary.find('{', cursor)) != std::string::npos) {
        const auto end = summary.find("\n  }", cursor);
        if (end == std::string::npos)
            break;
        const std::string_view object(summary.data() + cursor, end - cursor + 4);
        cursor = end + 4;

        if (!boolField(object, "decrypted"))
            continue;

        auto frame = intField(object, "frame");
        auto plaintextLength = intField(object, "plaintextLength");
        auto packetOffset = intField(object, "packetOffset");
        auto packetClass = stringField(object, "packetClass");
        auto plaintextPath = stringField(object, "plaintextPath");
        if (!frame || !plaintextLength || !packetOffset || !packetClass || !plaintextPath)
            continue;

        entries.push_back(SummaryEntry{.frame = *frame,
                                       .plaintextLength = *plaintextLength,
                                       .packetOffset = *packetOffset,
                                       .packetClass = *packetClass,
                                       .plaintextPath = normalizedRelativePath(*plaintextPath)});
    }

    return entries;
}

void require(bool condition, const std::string& message) {
    if (!condition)
        throw std::runtime_error(message);
}

void requireSettingsRow(const flow::SettingsRow& row, const ExpectedSettingsRow& expected, const std::string& label) {
    require(row.isCompact == expected.isCompact, label + " compact mismatch");
    require(row.channel == expected.channel, label + " channel mismatch");
    require(row.keyboardChannel == expected.keyboardChannel, label + " keyboard channel mismatch");
    require(row.hostName == expected.hostName, label + " host mismatch");
    require(row.enabled == expected.enabled, label + " enabled mismatch");
}

void testClipboardPayloadRoundTrips() {
    const Bytes updateBody = flow::makeClipboardUpdateBody("desktop-pc", "0123456789abcdef0123456789abcdef",
                                                           {"text/plain", "text/html"});
    auto updatePacket = flow::parseFarsPacketResult(updateBody);
    require(static_cast<bool>(updatePacket), "ClipboardUpdatePacket body did not parse");
    require(updatePacket.value().klass == "ClipboardUpdatePacket", "ClipboardUpdatePacket class mismatch");

    auto updateResult = flow::parseClipboardUpdatePayloadResult(updatePacket.value().payload);
    require(static_cast<bool>(updateResult), "ClipboardUpdatePacket Result payload did not parse");
    require(updateResult.value().hostName == "desktop-pc", "ClipboardUpdatePacket Result host mismatch");
    require(updateResult.value().clipboardId == "0123456789abcdef0123456789abcdef",
            "ClipboardUpdatePacket Result clipboardId mismatch");
    require((updateResult.value().formats == std::vector<std::string>{"text/plain", "text/html"}),
            "ClipboardUpdatePacket Result formats mismatch");

    flow::ClipboardUpdatePayload parsedUpdate;
    require(flow::parseClipboardUpdatePayload(updatePacket.value().payload, &parsedUpdate),
            "ClipboardUpdatePacket payload did not parse");
    require(parsedUpdate.hostName == "desktop-pc", "ClipboardUpdatePacket host mismatch");
    require(parsedUpdate.clipboardId == "0123456789abcdef0123456789abcdef",
            "ClipboardUpdatePacket clipboardId mismatch");
    require((parsedUpdate.formats == std::vector<std::string>{"text/plain", "text/html"}),
            "ClipboardUpdatePacket formats mismatch");

    const Bytes formatData = "hello clipboard";
    const Bytes formatBody = flow::makeFormatDataBody("desktop-pc", "0123456789abcdef0123456789abcdef",
                                                      "fedcba9876543210fedcba9876543210", "text/plain", formatData);
    auto formatPacket = flow::parseFarsPacketResult(formatBody);
    require(static_cast<bool>(formatPacket), "FormatDataPacket body did not parse");
    require(formatPacket.value().klass == "FormatDataPacket", "FormatDataPacket class mismatch");

    auto formatResult = flow::parseFormatDataPayloadResult(formatPacket.value().payload);
    require(static_cast<bool>(formatResult),
            "FormatDataPacket Result payload did not parse: " +
                (formatResult ? std::string{} : formatResult.error().message()));
    require(formatResult.value().hostName == "desktop-pc", "FormatDataPacket Result host mismatch");
    require(formatResult.value().clipboardId == "0123456789abcdef0123456789abcdef",
            "FormatDataPacket Result clipboardId mismatch");
    require(formatResult.value().requestId == "fedcba9876543210fedcba9876543210",
            "FormatDataPacket Result requestId mismatch");
    require(formatResult.value().formatName == "text/plain", "FormatDataPacket Result format mismatch");
    require(formatResult.value().data == formatData, "FormatDataPacket Result data mismatch");

    flow::FormatDataPayload parsedFormat;
    require(flow::parseFormatDataPayload(formatPacket.value().payload, &parsedFormat),
            "FormatDataPacket payload did not parse");
    require(parsedFormat.hostName == "desktop-pc", "FormatDataPacket host mismatch");
    require(parsedFormat.clipboardId == "0123456789abcdef0123456789abcdef",
            "FormatDataPacket clipboardId mismatch");
    require(parsedFormat.requestId == "fedcba9876543210fedcba9876543210",
            "FormatDataPacket requestId mismatch");
    require(parsedFormat.formatName == "text/plain", "FormatDataPacket format mismatch");
    require(parsedFormat.data == formatData, "FormatDataPacket data mismatch");

    const Bytes largeText(20 * 1024 * 1024, 't');
    const Bytes largeTextBody = flow::makeFormatDataBody(
        "desktop-pc", "0123456789abcdef0123456789abcdef", "large-text-request", "text/plain", largeText);
    const auto largeTextPacket = flow::parseFarsPacketResult(largeTextBody);
    require(static_cast<bool>(largeTextPacket), "large FormatDataPacket body did not parse");
    const auto largeTextResult = flow::parseFormatDataPayloadResult(largeTextPacket.value().payload);
    require(static_cast<bool>(largeTextResult), "large FormatDataPacket text did not decompress");
    require(largeTextResult.value().data == largeText, "large FormatDataPacket text was corrupted");

    const Bytes emptyTextBody = flow::makeFormatDataBody(
        "desktop-pc", "0123456789abcdef0123456789abcdef", "empty-text-request", "text/plain", {});
    const auto emptyTextPacket = flow::parseFarsPacketResult(emptyTextBody);
    require(static_cast<bool>(emptyTextPacket), "empty FormatDataPacket body did not parse");
    const auto emptyTextResult = flow::parseFormatDataPayloadResult(emptyTextPacket.value().payload);
    require(static_cast<bool>(emptyTextResult), "empty FormatDataPacket text did not decompress");
    require(emptyTextResult.value().data.empty(), "empty FormatDataPacket text was not preserved");

    Bytes malformedTextBody = flow::makeFormatDataBody(
        "desktop-pc", "0123456789abcdef0123456789abcdef", "bad-text-request", "text/plain", "compressed text");
    const Bytes validCompressedText = flow::deflateClipboardPayload("compressed text");
    const auto compressedOffset = malformedTextBody.rfind(validCompressedText);
    require(compressedOffset != Bytes::npos, "compressed text bytes not found in FormatDataPacket");
    malformedTextBody[compressedOffset + 2] = static_cast<char>(0xff);  // corrupt the DEFLATE stream
    const auto malformedTextPacket = flow::parseFarsPacketResult(malformedTextBody);
    require(static_cast<bool>(malformedTextPacket), "malformed FormatDataPacket envelope did not parse");
    const auto malformedTextResult = flow::parseFormatDataPayloadResult(malformedTextPacket.value().payload);
    require(!malformedTextResult, "malformed compressed text was accepted as clipboard text");

    Bytes badChecksum = validCompressedText;
    badChecksum.back() ^= 0x01;
    require(!flow::inflateClipboardPayloadChecked(badChecksum, flow::kMaxClipboardTextSize),
            "zlib stream with a corrupted Adler-32 checksum was accepted");

    const Bytes getFormatBody = flow::makeGetFormatDataBody("desktop-pc", "0123456789abcdef0123456789abcdef",
                                                            "fedcba9876543210fedcba9876543210", "text/plain");
    auto getFormatPacket = flow::parseFarsPacketResult(getFormatBody);
    require(static_cast<bool>(getFormatPacket), "GetFormatDataPacket body did not parse");
    require(getFormatPacket.value().klass == "GetFormatDataPacket", "GetFormatDataPacket class mismatch");

    flow::GetFormatDataPayload parsedGetFormat;
    require(flow::parseGetFormatDataPayload(getFormatPacket.value().payload, &parsedGetFormat),
            "GetFormatDataPacket payload did not parse");
    require(parsedGetFormat.hostName == "desktop-pc", "GetFormatDataPacket host mismatch");
    require(parsedGetFormat.clipboardId == "0123456789abcdef0123456789abcdef",
            "GetFormatDataPacket clipboardId mismatch");
    require(parsedGetFormat.requestId == "fedcba9876543210fedcba9876543210",
            "GetFormatDataPacket requestId mismatch");
    require(parsedGetFormat.formatName == "text/plain", "GetFormatDataPacket format mismatch");

    require(flow::classifyClipboardPacket("ClipboardUpdatePacket") == flow::ClipboardPacketKind::Update,
            "ClipboardUpdatePacket classification mismatch");
    require(flow::classifyClipboardPacket("GetFormatDataPacket") == flow::ClipboardPacketKind::GetFormatData,
            "GetFormatDataPacket classification mismatch");
    require(flow::classifyClipboardPacket("FormatDataPacket") == flow::ClipboardPacketKind::FormatData,
            "FormatDataPacket classification mismatch");
    require(flow::classifyClipboardPacket("SomethingElse") == flow::ClipboardPacketKind::Unknown,
            "clipboard packet unknown classification mismatch");
}

void testClipboardFrameRoundTrips() {
    bool ok = false;
    std::string error;
    const Bytes sessionKeyId = flow::hexToBytes(flow::kBootstrapKeyIdHex, &ok, &error);
    require(ok && sessionKeyId.size() == 32, "clipboard frame key id decode failed: " + error);
    const Bytes sessionKey = flow::hexToBytes(flow::kBootstrapKeyHex, &ok, &error);
    require(ok && sessionKey.size() == 32, "clipboard frame key decode failed: " + error);

    auto decryptClipboardFrame = [&](const Bytes& frameBytes) {
        Frame frame;
        require(flow::parseMarconiFrame(frameBytes, &frame, &error), "clipboard frame parse failed: " + error);
        Bytes plaintext;
        require(flow::decryptAesGcm(frame, sessionKey, &plaintext, &error), "clipboard frame decrypt failed: " + error);
        auto packet = flow::parsePlaintextFarsPacket(plaintext);
        require(packet.klass() == "GlobalDataPacket", "clipboard outer class mismatch");
        std::string innerClass;
        Bytes innerPayload;
        std::string ownerHost;
        require(flow::parseGlobalDataPayload(packet.payload(), &innerClass, &innerPayload, &ownerHost),
                "clipboard global payload parse failed");
        return std::tuple<std::string, Bytes, std::string>{innerClass, innerPayload, ownerHost};
    };

    const Bytes getFormatFrame = flow::makeGetFormatDataFrame(
        "desktop-pc", "0123456789abcdef0123456789abcdef", "fedcba9876543210fedcba9876543210", "text/plain",
        sessionKeyId, sessionKey, &error);
    require(!getFormatFrame.empty(), "GetFormatData frame build failed: " + error);
    auto [getClass, getPayload, getOwner] = decryptClipboardFrame(getFormatFrame);
    require(getClass == "GetFormatDataPacket", "GetFormatData frame inner class mismatch");
    require(getOwner == "desktop-pc", "GetFormatData frame owner mismatch");
    flow::GetFormatDataPayload parsedGetFormat;
    require(flow::parseGetFormatDataPayload(getPayload, &parsedGetFormat),
            "GetFormatData frame inner payload parse failed");
    require(parsedGetFormat.hostName == "desktop-pc", "GetFormatData frame host mismatch");
    require(parsedGetFormat.clipboardId == "0123456789abcdef0123456789abcdef",
            "GetFormatData frame clipboardId mismatch");
    require(parsedGetFormat.requestId == "fedcba9876543210fedcba9876543210",
            "GetFormatData frame requestId mismatch");
    require(parsedGetFormat.formatName == "text/plain", "GetFormatData frame format mismatch");

    const Bytes formatFrame = flow::makeFormatDataFrame(
        "desktop-pc", "0123456789abcdef0123456789abcdef", "fedcba9876543210fedcba9876543210", "text/plain",
        "clipboard data", sessionKeyId, sessionKey, &error);
    require(!formatFrame.empty(), "FormatData frame build failed: " + error);
    auto [formatClass, formatPayload, formatOwner] = decryptClipboardFrame(formatFrame);
    require(formatClass == "FormatDataPacket", "FormatData frame inner class mismatch");
    require(formatOwner == "desktop-pc", "FormatData frame owner mismatch");
    flow::FormatDataPayload parsedFormat;
    require(flow::parseFormatDataPayload(formatPayload, &parsedFormat), "FormatData frame inner payload parse failed");
    require(parsedFormat.hostName == "desktop-pc", "FormatData frame host mismatch");
    require(parsedFormat.clipboardId == "0123456789abcdef0123456789abcdef",
            "FormatData frame clipboardId mismatch");
    require(parsedFormat.requestId == "fedcba9876543210fedcba9876543210",
            "FormatData frame requestId mismatch");
    require(parsedFormat.formatName == "text/plain", "FormatData frame format mismatch");
    require(parsedFormat.data == "clipboard data", "FormatData frame data mismatch");
}

void testFileClipboardPayloadRoundTrips() {
    flow::FileDescriptor descriptor;
    descriptor.flags = 0;
    descriptor.hasEntry = 1;
    descriptor.fileName = "report final.txt";
    descriptor.filePath = "/tmp/report final.txt";
    descriptor.fileSize = 13;

    const Bytes descriptorsBody =
        flow::makeFileDescriptorsBody("desktop-pc", "clipboard-id", "request-id", {descriptor});
    const auto descriptorsPacket = flow::parseFarsPacketResult(descriptorsBody);
    require(static_cast<bool>(descriptorsPacket), "FileDescriptorsPacket body did not parse");
    auto descriptors = flow::parseFileDescriptorsPayloadResult(descriptorsPacket.value().payload);
    require(static_cast<bool>(descriptors), "FileDescriptorsPacket payload did not parse");
    require(descriptors.value().descriptors.size() == 1, "FileDescriptorsPacket descriptor count mismatch");
    require(descriptors.value().descriptors[0].fileName == descriptor.fileName,
            "FileDescriptorsPacket filename mismatch");
    require(descriptors.value().descriptors[0].filePath == descriptor.filePath,
            "FileDescriptorsPacket path with spaces mismatch");

    const Bytes getDataBody = flow::makeGetFileDataBody("desktop-pc", "clipboard-id", "request-id",
                                                        descriptor.filePath, descriptor);
    const auto getDataPacket = flow::parseFarsPacketResult(getDataBody);
    require(static_cast<bool>(getDataPacket), "GetFileDataPacket body did not parse");
    auto getData = flow::parseGetFileDataPayloadResult(getDataPacket.value().payload);
    require(static_cast<bool>(getData), "GetFileDataPacket payload did not parse");
    require(getData.value().filePath == descriptor.filePath, "GetFileDataPacket path mismatch");
    require(getData.value().offset == 0 && getData.value().totalSize == descriptor.fileSize,
            "GetFileDataPacket range mismatch");

    const Bytes content = "hello file data";
    descriptor.fileSize = content.size();
    const Bytes fileDataBody = flow::makeFileDataBody("desktop-pc", "clipboard-id", "request-id",
                                                      descriptor.filePath, descriptor, content);
    const auto fileDataPacket = flow::parseFarsPacketResult(fileDataBody);
    require(static_cast<bool>(fileDataPacket), "FileDataPacket body did not parse");
    auto fileData = flow::parseFileDataPayloadResult(fileDataPacket.value().payload);
    require(static_cast<bool>(fileData), "FileDataPacket payload did not parse");
    require(fileData.value().data == content, "FileDataPacket content mismatch");

    const std::uint64_t chunkOffset = 6;
    const Bytes chunkData = content.substr(static_cast<std::size_t>(chunkOffset));
    const Bytes chunkBody = flow::makeFileDataBody("desktop-pc", "clipboard-id", "chunk-request-id",
                                                   descriptor.filePath, descriptor, chunkData, chunkOffset);
    const auto chunkPacket = flow::parseFarsPacketResult(chunkBody);
    require(static_cast<bool>(chunkPacket), "chunked FileDataPacket body did not parse");
    const auto chunk = flow::parseFileDataPayloadResult(chunkPacket.value().payload);
    require(static_cast<bool>(chunk), "chunked FileDataPacket payload did not parse");
    require(chunk.value().offset == chunkOffset && chunk.value().totalSize == content.size(),
            "chunked FileDataPacket range mismatch");
    require(chunk.value().data == chunkData, "chunked FileDataPacket data mismatch");

    // Exercise the previous 16 MiB failure boundary with highly compressible
    // data, which must be inflated rather than silently returned compressed.
    const Bytes largeContent(20 * 1024 * 1024, 'x');
    descriptor.fileSize = largeContent.size();
    const Bytes largeFileDataBody = flow::makeFileDataBody("desktop-pc", "clipboard-id", "large-request-id",
                                                           descriptor.filePath, descriptor, largeContent);
    const auto largeFileDataPacket = flow::parseFarsPacketResult(largeFileDataBody);
    require(static_cast<bool>(largeFileDataPacket), "large FileDataPacket body did not parse");
    auto largeFileData = flow::parseFileDataPayloadResult(largeFileDataPacket.value().payload);
    require(static_cast<bool>(largeFileData), "large FileDataPacket payload did not parse");
    require(largeFileData.value().data == largeContent, "large FileDataPacket was not fully inflated");
}

void testDeviceIdentityFromUniqAndOverride() {
    bool ok = false;
    const Bytes expectedIdentity = flow::hexToBytes("0006b02355667788", &ok);
    require(ok, "expected identity decode failed");
    const Bytes defaultIdentity = flow::hexToBytes("0006b0234c477493", &ok);
    require(ok, "default identity decode failed");

    const Bytes derivedIdentity = flow::makeDeviceIdentityFromUniq("11-22-33-44-55-66-77-88");
    require(derivedIdentity == expectedIdentity, "derived device identity mismatch");

    {
        ScopedConfiguredDeviceIdentity configuredIdentity(expectedIdentity);
        const Bytes body = flow::buildDiscoveryBody(2);
        auto packet = flow::parseFarsPacketResult(body);
        require(static_cast<bool>(packet), "identity override discovery body did not parse");
        require(packet.value().payload.substr(0, expectedIdentity.size()) == expectedIdentity,
                "identity override did not affect discovery payload prefix");
    }

    flow::setConfiguredDeviceIdentity(defaultIdentity);
}

void testDeviceDataInnerFrameRoundTrip() {
    const Bytes innerFrame = "synthetic inner frame";
    const Bytes deviceBody = flow::makeDeviceDataBody(innerFrame, 2);
    auto devicePacket = flow::parseFarsPacketResult(deviceBody);
    require(static_cast<bool>(devicePacket), "DeviceDataPacket body did not parse");
    require(devicePacket.value().klass == "DeviceDataPacket", "DeviceDataPacket class mismatch");

    auto extracted = flow::extractDeviceDataInnerFrameResult(devicePacket.value().payload);
    require(static_cast<bool>(extracted), "DeviceDataPacket Result inner frame extraction failed");
    require(extracted.value() == innerFrame, "DeviceDataPacket Result inner frame mismatch");

    Bytes legacyInnerFrame;
    std::string error;
    require(flow::extractDeviceDataInnerFrame(devicePacket.value().payload, &legacyInnerFrame, &error),
            "DeviceDataPacket legacy inner frame extraction failed: " + error);
    require(legacyInnerFrame == innerFrame, "DeviceDataPacket legacy inner frame mismatch");
}

void testSettingsPacketPreservesExplicitKeyboardChannels() {
    const Bytes body = flow::makeSettingsBody("desktop-pc", 0, "dinm1H85271XBC", 2, 1, true, true, 1, 2);
    auto packet = flow::parseFarsPacketResult(body);
    require(static_cast<bool>(packet), "SettingsPacket body did not parse");
    require(packet.value().klass == "SettingsPacket", "SettingsPacket class mismatch");

    const auto rows = flow::parseSettingsRows(packet.value().payload);
    require(rows.size() == 3, "SettingsPacket rows count mismatch");

    const auto& localRow = rows[0];
    require(localRow.hostName == "desktop-pc", "SettingsPacket local host mismatch");
    require(localRow.isCompact, "SettingsPacket local row should be compact");
    require(localRow.channel == 0, "SettingsPacket local channel mismatch");
    require(localRow.keyboardChannel == 0, "SettingsPacket local keyboard channel mismatch");

    const auto& gapRow = rows[1];
    require(gapRow.hostName.empty(), "SettingsPacket gap row host mismatch");
    require(!gapRow.isCompact, "SettingsPacket gap row should be full");
    require(gapRow.channel == 1, "SettingsPacket gap row channel mismatch");
    require(gapRow.keyboardChannel == 0xffffffffU, "SettingsPacket gap row keyboard channel mismatch");

    const auto& peerRow = rows[2];
    require(peerRow.hostName == "dinm1H85271XBC", "SettingsPacket peer host mismatch");
    require(peerRow.channel == 2, "SettingsPacket peer channel mismatch");
    require(peerRow.keyboardChannel == 2, "SettingsPacket peer keyboard channel mismatch");
}

void testSettingsPacketDefaultsLocalKeyboardChannelForPeerZero() {
    const Bytes body = flow::makeSettingsBody("desktop-pc", 0, "dinm1H85271XBC", 2, 1, true, true, 2);
    auto packet = flow::parseFarsPacketResult(body);
    require(static_cast<bool>(packet), "default SettingsPacket body did not parse");

    const std::string payloadHex = flow::bytesToHex(packet.value().payload);
    require(payloadHex.find("0100010100010006b35b42c457360000000000000000") != std::string::npos,
            "default SettingsPacket state blob did not encode local keyboard channel");

    const auto rows = flow::parseSettingsRows(packet.value().payload);
    require(rows.size() == 3, "default SettingsPacket rows count mismatch");
    require(rows[0].isCompact, "default SettingsPacket local row should be compact");
    require(rows[0].channel == 0, "default SettingsPacket local channel mismatch");
    require(rows[0].keyboardChannel == 0, "default SettingsPacket local keyboard channel mismatch");
    require(rows[1].hostName.empty(), "default SettingsPacket gap row host mismatch");
    require(rows[1].channel == 1, "default SettingsPacket gap row channel mismatch");
    require(rows[1].keyboardChannel == 0xffffffffu, "default SettingsPacket gap row keyboard channel mismatch");
    require(rows[2].channel == 2, "default SettingsPacket peer channel mismatch");
    require(rows[2].keyboardChannel == 2, "default SettingsPacket peer keyboard channel mismatch");
}

void testPlaceholderSettingsPacketParsesCompactAndFullRows() {
    bool ok = false;
    const Bytes payload = flow::hexToBytes(
        "0006b0234c477493000000020000003e15686f72697a6f6e74616c"
        "010001010000ffffffffffffffff00000000ffffffff"
        "156465736b746f702d706301"
        "00000001ffffffff0101"
        "00000002ffffffff1d64696e6d3148383532373158424301",
        &ok);
    require(ok, "placeholder SettingsPacket payload decode failed");

    const auto rows = flow::parseSettingsRows(payload);
    require(rows.size() == 3, "placeholder SettingsPacket rows count mismatch");

    require(rows[0].isCompact, "placeholder SettingsPacket local row should be compact");
    require(rows[0].channel == 0, "placeholder SettingsPacket compact row channel mismatch");
    require(rows[0].keyboardChannel == 0, "placeholder SettingsPacket compact row keyboard mismatch");
    require(rows[0].hostName == "desktop-pc", "placeholder SettingsPacket compact row host mismatch");

    require(!rows[1].isCompact, "placeholder SettingsPacket middle row should be full");
    require(rows[1].channel == 1, "placeholder SettingsPacket middle row channel mismatch");
    require(rows[1].keyboardChannel == 0xffffffffu, "placeholder SettingsPacket middle row keyboard mismatch");
    require(rows[1].hostName.empty(), "placeholder SettingsPacket middle row host should be empty");

    require(!rows[2].isCompact, "placeholder SettingsPacket peer row should be full");
    require(rows[2].channel == 2, "placeholder SettingsPacket peer row channel mismatch");
    require(rows[2].keyboardChannel == 0xffffffffu, "placeholder SettingsPacket peer row keyboard mismatch");
    require(rows[2].hostName == "dinm1H85271XBC", "placeholder SettingsPacket peer row host mismatch");

    const auto plan = flow::analyzeSettingsReplyPlan(rows, "desktop-pc", 0, "dinm1H85271XBC", 2);
    require(plan.action == flow::SettingsReplyPlan::Action::Reply,
            "placeholder SettingsPacket should yield a corrected reply plan");
    require(plan.localChannel.value() == 0, "placeholder SettingsPacket reply local channel mismatch");
    require(plan.localKeyboardChannel.value() == 1, "placeholder SettingsPacket reply local keyboard mismatch");
    require(plan.peerChannel.value() == 2, "placeholder SettingsPacket reply peer channel mismatch");
    require(plan.peerKeyboardChannel.value() == 2, "placeholder SettingsPacket reply peer keyboard mismatch");
}

void testX25519RejectsSmallOrderSharedSecret() {
    bool ok = false;
    const Bytes privateKey(32, '\x11');
    const Bytes smallOrderPoint =
        flow::hexToBytes("e0eb7a7c3b41b8ae1656e3faf19fc46ada098deb9c32b1fd866205165f49b800", &ok);
    require(ok, "small-order X25519 point decode failed");

    std::string error;
    const Bytes secret = flow::deriveX25519SharedSecret(privateKey, smallOrderPoint, &error);
    require(secret.empty(), "small-order X25519 input should be rejected");
    require(!error.empty(), "small-order X25519 rejection should provide an error");
}

void testDiscoveryDatagramParsesObservation() {
    bool ok = false;
    std::string error;
    const Bytes bootstrapKeyId = flow::hexToBytes(flow::kBootstrapKeyIdHex, &ok, &error);
    require(ok && !bootstrapKeyId.empty(), "bootstrap key id decode failed: " + error);
    const Bytes bootstrapKey = flow::hexToBytes(flow::kBootstrapKeyHex, &ok, &error);
    require(ok && !bootstrapKey.empty(), "bootstrap key decode failed: " + error);

    const Bytes beacon = flow::makeBeaconFrame("desktop-pc", 2, bootstrapKeyId, bootstrapKey, &error);
    require(!beacon.empty(), "BeaconPacket frame build failed: " + error);

    const auto observation = flow::parseDiscoveryDatagram(beacon, bootstrapKeyId, bootstrapKey);
    require(observation.has_value(), "BeaconPacket observation parse failed");
    require(observation->packetClass == "BeaconPacket", "BeaconPacket observation class mismatch");
    require(observation->hostName == "desktop-pc", "BeaconPacket observation host mismatch");
    require(observation->flowChannel == std::optional<std::uint32_t>(2),
            "BeaconPacket observation flow channel mismatch");
    require(observation->keyId == bootstrapKeyId, "BeaconPacket observation key id mismatch");
}

void testTemplateReplyPreservesChannelZeroTopology() {
    bool ok = false;
    const Bytes placeholderPayload = flow::hexToBytes(
        "0006b0234c477493000000020000003e15686f72697a6f6e74616c"
        "010001010000ffffffffffffffff00000000ffffffff"
        "156465736b746f702d706301"
        "00000001ffffffff0101"
        "00000002ffffffff1d64696e6d3148383532373158424301",
        &ok);
    require(ok, "channel-zero template payload decode failed");
    const auto rows = flow::parseSettingsRows(placeholderPayload);

    const Bytes body =
        flow::makeSettingsBodyFromTemplateRows(rows, "desktop-pc", 0, 1, "dinm1H85271XBC", 2, 2, 15858, true, true);
    auto packet = flow::parseFarsPacketResult(body);
    require(static_cast<bool>(packet), "channel-zero template SettingsPacket body did not parse");
    const auto replyRows = flow::parseSettingsRows(packet.value().payload);
    require(replyRows.size() == 3, "channel-zero template reply rows count mismatch");
    require(replyRows[0].isCompact && replyRows[0].hostName == "desktop-pc",
            "channel-zero template compact local row mismatch");
    require(replyRows[1].channel == 1 && replyRows[1].hostName.empty() && replyRows[1].keyboardChannel == 0xffffffffu,
            "channel-zero template gap row mismatch");
    require(replyRows[2].channel == 2 && replyRows[2].hostName == "dinm1H85271XBC" &&
                replyRows[2].keyboardChannel == 2,
            "channel-zero template peer row mismatch");
}

void testTemplateReplyPreservesNoKeyboardPlaceholder() {
    bool ok = false;
    const Bytes placeholderPayload = flow::hexToBytes(
        "0006b0234c477493000000020000003e15686f72697a6f6e74616c"
        "010001010000ffffffffffffffff00000000ffffffff"
        "156465736b746f702d706301"
        "00000001ffffffff0101"
        "00000002ffffffff1d64696e6d3148383532373158424301",
        &ok);
    require(ok, "no-keyboard template payload decode failed");
    const auto rows = flow::parseSettingsRows(placeholderPayload);

    const Bytes body =
        flow::makeSettingsBodyFromTemplateRows(rows, "desktop-pc", 0, flow::unsetSettingsKeyboardChannel(),
                                               "dinm1H85271XBC", 2, 0xffffffffu, 15858, true, true);
    auto packet = flow::parseFarsPacketResult(body);
    require(static_cast<bool>(packet), "no-keyboard template SettingsPacket body did not parse");

    const std::string payloadHex = flow::bytesToHex(packet.value().payload);
    require(payloadHex.find("010001010000ffffffffffffffff00000000ffffffff") != std::string::npos,
            "no-keyboard template state blob did not preserve placeholder keyboard state");

    const auto replyRows = flow::parseSettingsRows(packet.value().payload);
    require(replyRows.size() == 3, "no-keyboard template reply rows count mismatch");
    require(replyRows[0].isCompact && replyRows[0].hostName == "desktop-pc",
            "no-keyboard template compact local row mismatch");
    require(replyRows[1].channel == 1 && replyRows[1].hostName.empty() && replyRows[1].keyboardChannel == 0xffffffffu,
            "no-keyboard template gap row mismatch");
    require(replyRows[2].channel == 2 && replyRows[2].hostName == "dinm1H85271XBC" &&
                replyRows[2].keyboardChannel == 0xffffffffu,
            "no-keyboard template peer row mismatch");
}

void testTemplateReplyPreservesChannelOneTopology() {
    bool ok = false;
    const Bytes settledPayload = flow::hexToBytes(
        "0006b0234c4774930000000100003dd0"
        "15686f72697a6f6e74616c"
        "0100010100000006b35b42c457360000000000000000"
        "1f4445534b544f502d364a4b43474e3001"
        "00000001000000011f4445534b544f502d4248534541503901"
        "00000002ffffffff1d64696e6d3148383532373158424301",
        &ok);
    require(ok, "channel-one template payload decode failed");
    const auto rows = flow::parseSettingsRows(settledPayload);

    const Bytes body =
        flow::makeSettingsBodyFromTemplateRows(rows, "DESKTOP-BHSEAP9", 1, 1, "dinm1H85271XBC", 2, 2, 15888, true, true);
    auto packet = flow::parseFarsPacketResult(body);
    require(static_cast<bool>(packet), "channel-one template SettingsPacket body did not parse");
    const auto replyRows = flow::parseSettingsRows(packet.value().payload);
    require(replyRows.size() == 3, "channel-one template reply rows count mismatch");
    require(replyRows[0].isCompact && replyRows[0].hostName == "DESKTOP-6JKCGN0",
            "channel-one template compact peer0 row mismatch");
    require(
        replyRows[1].channel == 1 && replyRows[1].hostName == "DESKTOP-BHSEAP9" && replyRows[1].keyboardChannel == 1,
        "channel-one template local row mismatch");
    require(replyRows[2].channel == 2 && replyRows[2].hostName == "dinm1H85271XBC" &&
                replyRows[2].keyboardChannel == 2,
            "channel-one template peer row mismatch");
}

void testSettledChannelZeroPairingFixture() {
    bool ok = false;
    const Bytes placeholderPayload = flow::hexToBytes(
        "0006b0234c4774930000000200003dce"
        "15686f72697a6f6e74616c"
        "010001010000ffffffffffffffff00000000ffffffff"
        "1f4445534b544f502d364a4b43474e3001"
        "00000001ffffffff0101"
        "00000002ffffffff1d64696e6d3148383532373158424301",
        &ok);
    require(ok, "settled channel-zero placeholder decode failed");

    const auto peerRows = flow::parseSettingsRows(placeholderPayload);
    require(peerRows.size() == 3, "settled channel-zero placeholder rows count mismatch");

    const auto plan = flow::analyzeSettingsReplyPlan(peerRows, "DESKTOP-6JKCGN0", 0, "dinm1H85271XBC", 2);
    require(plan.action == flow::SettingsReplyPlan::Action::Reply, "settled channel-zero placeholder should reply");

    const Bytes replyBody = flow::makeSettingsBodyFromTemplateRows(
        peerRows, "DESKTOP-6JKCGN0", plan.localChannel.value(), plan.localKeyboardChannel.value(), "dinm1H85271XBC",
        plan.peerChannel.value(), plan.peerKeyboardChannel.value(), 0x3dd1, true, true);
    const auto packet = flow::parseFarsPacketResult(replyBody);
    require(static_cast<bool>(packet), "settled channel-zero reply body did not parse");

    const auto replyRows = flow::parseSettingsRows(packet.value().payload);
    require(replyRows.size() == 3, "settled channel-zero reply rows count mismatch");
    requireSettingsRow(
        replyRows[0],
        {.isCompact = true, .channel = 0, .keyboardChannel = 0, .hostName = "DESKTOP-6JKCGN0", .enabled = 1},
        "settled channel-zero local row");
    requireSettingsRow(replyRows[1],
                       {.isCompact = false, .channel = 1, .keyboardChannel = 0xffffffffu, .hostName = "", .enabled = 1},
                       "settled channel-zero gap row");
    requireSettingsRow(
        replyRows[2], {.isCompact = false, .channel = 2, .keyboardChannel = 2, .hostName = "dinm1H85271XBC", .enabled = 1},
        "settled channel-zero peer row");
}

void testMixedChannelZeroPlaceholderPeerFixture() {
    bool ok = false;
    const Bytes mixedPayload = flow::hexToBytes(
        "0006b0234c4774930000000200003e17"
        "15686f72697a6f6e74616c"
        "010001010000ffffffffffffffff00000000ffffffff"
        "156465736b746f702d706301"
        "00000001ffffffff0101"
        "00000002000000021d64696e6d3148383532373158424301",
        &ok);
    require(ok, "mixed channel-zero placeholder decode failed");

    const auto peerRows = flow::parseSettingsRows(mixedPayload);
    require(peerRows.size() == 3, "mixed channel-zero placeholder rows count mismatch");

    const auto plan = flow::analyzeSettingsReplyPlan(peerRows, "desktop-pc", 0, "dinm1H85271XBC", 2);
    require(plan.action == flow::SettingsReplyPlan::Action::Reply,
            "mixed channel-zero placeholder should reply");
    require(plan.localChannel.value() == 0, "mixed channel-zero local channel mismatch");
    require(plan.localKeyboardChannel.value() == 1, "mixed channel-zero local keyboard mismatch");
    require(plan.peerChannel.value() == 2, "mixed channel-zero peer channel mismatch");
    require(plan.peerKeyboardChannel.value() == 2, "mixed channel-zero peer keyboard mismatch");
}

void testTemplateReplyPreservesChannelTwoTopology() {
    const std::vector<flow::SettingsRow> templateRows{
        {.isCompact = true, .channel = 0, .keyboardChannel = 0, .hostName = "DESKTOP-6JKCGN0", .enabled = 1},
        {.isCompact = false, .channel = 1, .keyboardChannel = 0xffffffffu, .hostName = "", .enabled = 1},
        {.isCompact = false, .channel = 2, .keyboardChannel = 2, .hostName = "desktop-pc", .enabled = 1},
        {.isCompact = false, .channel = 3, .keyboardChannel = 0xffffffffu, .hostName = "dinm1H85271XBC", .enabled = 1},
    };

    const Bytes body = flow::makeSettingsBodyFromTemplateRows(templateRows, "desktop-pc", 2, 2, "dinm1H85271XBC", 3,
                                                              0xffffffffu, 0x3de2, true, true);
    const auto packet = flow::parseFarsPacketResult(body);
    require(static_cast<bool>(packet), "channel-two template SettingsPacket body did not parse");
    const auto replyRows = flow::parseSettingsRows(packet.value().payload);
    require(replyRows.size() == 4, "channel-two template reply rows count mismatch");
    requireSettingsRow(
        replyRows[0],
        {.isCompact = true, .channel = 0, .keyboardChannel = 0, .hostName = "DESKTOP-6JKCGN0", .enabled = 1},
        "channel-two template compact row");
    requireSettingsRow(replyRows[1],
                       {.isCompact = false, .channel = 1, .keyboardChannel = 0xffffffffu, .hostName = "", .enabled = 1},
                       "channel-two template gap row");
    requireSettingsRow(replyRows[2],
                       {.isCompact = false, .channel = 2, .keyboardChannel = 2, .hostName = "desktop-pc", .enabled = 1},
                       "channel-two template local row");
    requireSettingsRow(
        replyRows[3],
        {.isCompact = false, .channel = 3, .keyboardChannel = 0xffffffffu, .hostName = "dinm1H85271XBC", .enabled = 1},
        "channel-two template peer row");
}

}  // namespace

int main() {
    namespace fs = std::filesystem;
    bool defaultIdentityOk = false;
    const Bytes defaultIdentity = flow::hexToBytes("0006b0234c477493", &defaultIdentityOk);
    require(defaultIdentityOk, "default identity decode failed");
    ScopedConfiguredDeviceIdentity configuredIdentity(defaultIdentity);

    testDeviceIdentityFromUniqAndOverride();
    testClipboardPayloadRoundTrips();
    testClipboardFrameRoundTrips();
    testFileClipboardPayloadRoundTrips();
    testDeviceDataInnerFrameRoundTrip();
    testSettingsPacketPreservesExplicitKeyboardChannels();
    testSettingsPacketDefaultsLocalKeyboardChannelForPeerZero();
    testPlaceholderSettingsPacketParsesCompactAndFullRows();
    testX25519RejectsSmallOrderSharedSecret();
    testDiscoveryDatagramParsesObservation();
    testTemplateReplyPreservesChannelZeroTopology();
    testTemplateReplyPreservesNoKeyboardPlaceholder();
    testTemplateReplyPreservesChannelOneTopology();
    testSettledChannelZeroPairingFixture();
    testMixedChannelZeroPlaceholderPeerFixture();
    testTemplateReplyPreservesChannelTwoTopology();

    const fs::path extractedRoot = resolveExtractedRoot();
    const fs::path summaryPath = extractedRoot / "decrypted/flow172_to_27_actions_20260525_1631/summary.json";
    require(fs::exists(summaryPath), "missing extracted packet summary: " + summaryPath.string());

    const auto entries = loadSummary(summaryPath);
    require(!entries.empty(), "summary did not contain decrypted plaintext entries");

    std::map<std::string, int> classCounts;
    std::map<std::string, int> globalInnerClassCounts;
    int checked = 0;
    for (const auto& entry : entries) {
        const fs::path plaintextPath = extractedRoot / entry.plaintextPath;
        require(fs::exists(plaintextPath), "missing plaintext fixture: " + plaintextPath.string());

        const Bytes plaintext = readFileBytes(plaintextPath);
        require(static_cast<int>(plaintext.size()) == entry.plaintextLength,
                "plaintext length mismatch for frame " + std::to_string(entry.frame));
        require(flow::plaintextPacketOffset(plaintext) == entry.packetOffset,
                "packet offset mismatch for frame " + std::to_string(entry.frame));

        const Bytes body = plaintext.substr(static_cast<std::size_t>(entry.packetOffset));
        auto result = flow::parseFarsPacketResult(body);
        require(static_cast<bool>(result), "parseFarsPacketResult failed for frame " + std::to_string(entry.frame));
        require(result.value().klass == entry.packetClass,
                "packet class mismatch for frame " + std::to_string(entry.frame));

        std::string legacyClass;
        Bytes legacyPayload;
        require(flow::parseFarsPacket(body, &legacyClass, &legacyPayload),
                "legacy parseFarsPacket failed for frame " + std::to_string(entry.frame));
        require(legacyClass == result.value().klass && legacyPayload == result.value().payload,
                "legacy parseFarsPacket wrapper diverged for frame " + std::to_string(entry.frame));

        if (result.value().klass == "GlobalDataPacket") {
            auto globalResult = flow::parseGlobalDataPayloadResult(result.value().payload);
            require(static_cast<bool>(globalResult),
                    "parseGlobalDataPayloadResult failed for frame " + std::to_string(entry.frame));

            std::string legacyInnerClass;
            Bytes legacyInnerPayload;
            std::string legacyOwnerHost;
            require(flow::parseGlobalDataPayload(result.value().payload, &legacyInnerClass, &legacyInnerPayload,
                                                 &legacyOwnerHost),
                    "legacy parseGlobalDataPayload failed for frame " + std::to_string(entry.frame));
            require(legacyOwnerHost == globalResult.value().ownerHostName &&
                        legacyInnerClass == globalResult.value().inner.klass &&
                        legacyInnerPayload == globalResult.value().inner.payload,
                    "legacy parseGlobalDataPayload wrapper diverged for frame " + std::to_string(entry.frame));
            ++globalInnerClassCounts[globalResult.value().inner.klass];
        }

        ++classCounts[result.value().klass];
        ++checked;
    }

    require(checked >= 20, "too few extracted packets checked");
    require(classCounts["HeartbeatPacket"] > 0, "HeartbeatPacket fixture coverage missing");
    require(classCounts["DeviceDataPacket"] > 0, "DeviceDataPacket fixture coverage missing");
    require(classCounts["GlobalDataPacket"] > 0, "GlobalDataPacket fixture coverage missing");
    require(globalInnerClassCounts["SetOwnerPacket"] > 0, "GlobalData SetOwnerPacket fixture coverage missing");

    bool ok = false;
    std::string error;
    const Bytes keyId = flow::hexToBytes(flow::kBootstrapKeyIdHex, &ok, &error);
    require(ok && keyId.size() == 32, "bootstrap key id fixture decode failed: " + error);
    const Bytes key = flow::hexToBytes(flow::kBootstrapKeyHex, &ok, &error);
    require(ok && key.size() == 32, "bootstrap key fixture decode failed: " + error);

    const Bytes samplePlaintext = readFileBytes(extractedRoot / entries.front().plaintextPath);
    const Bytes frameBytes = flow::buildMarconiFrame(keyId, key, samplePlaintext, &error);
    require(!frameBytes.empty(), "buildMarconiFrame failed: " + error);

    Frame frame;
    require(flow::parseMarconiFrame(frameBytes, &frame, &error), "parseMarconiFrame failed: " + error);
    require(frame.nonce.size() == flow::kAesGcmNonceBytes, "unexpected Marconi frame nonce length");
    Bytes decrypted;
    require(flow::decryptAesGcm(frame, key, &decrypted, &error), "decryptAesGcm failed: " + error);
    require(decrypted == samplePlaintext, "Marconi frame round trip changed plaintext");

    std::cout << "checked " << checked << " extracted plaintext packets across " << classCounts.size()
              << " packet classes\n";
    return 0;
}
