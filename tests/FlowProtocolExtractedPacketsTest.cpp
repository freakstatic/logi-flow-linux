#include "logi/flow/lib/ClipboardInflate.hpp"
#include "logi/flow/lib/FlowProtocol.hpp"
#include "logi/flow/lib/PlaintextPacket.hpp"

#include "fixtures/SettingsCounterEvidence.hpp"

#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

namespace {

namespace flow = logi::flow::lib;
using flow::Bytes;
using flow::Frame;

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

void require(bool condition, const std::string& message) {
    if (!condition)
        throw std::runtime_error(message);
}

void writeBe16(Bytes& bytes, std::size_t offset, std::uint16_t value) {
    bytes[offset] = static_cast<char>((value >> 8) & 0xff);
    bytes[offset + 1] = static_cast<char>(value & 0xff);
}

void writeBe32(Bytes& bytes, std::size_t offset, std::uint32_t value) {
    bytes[offset] = static_cast<char>((value >> 24) & 0xff);
    bytes[offset + 1] = static_cast<char>((value >> 16) & 0xff);
    bytes[offset + 2] = static_cast<char>((value >> 8) & 0xff);
    bytes[offset + 3] = static_cast<char>(value & 0xff);
}

Bytes makeSyntheticMarconiFrame(std::uint32_t framePayloadLength, std::uint16_t ivLength,
                                std::uint32_t ciphertextLength, std::uint16_t macLength) {
    constexpr std::size_t kFrameHeaderSize = 36;  // 32-byte keyId + 4-byte payload length
    Bytes payload(kFrameHeaderSize + framePayloadLength, '\0');
    writeBe32(payload, 32, framePayloadLength);
    writeBe16(payload, kFrameHeaderSize, ivLength);
    writeBe32(payload, kFrameHeaderSize + 2, ciphertextLength);
    writeBe16(payload, kFrameHeaderSize + 6, macLength);
    return payload;
}

void testMarconiFrameRejectsInvalidLengths() {
    std::string error;
    Frame frame;
    const Bytes valid = makeSyntheticMarconiFrame(37, flow::kAesGcmNonceBytes, 1, flow::kAesGcmTagBytes);
    require(flow::parseMarconiFrame(valid, &frame, &error), "valid synthetic Marconi frame was rejected: " + error);
    require(frame.nonce.size() == flow::kAesGcmNonceBytes && frame.ciphertext.size() == 1 &&
                frame.tag.size() == flow::kAesGcmTagBytes,
            "valid synthetic Marconi frame lengths were not preserved");

    Frame directDecryptFrame = frame;
    directDecryptFrame.macLength = 1;
    directDecryptFrame.tag.resize(1);
    Bytes plaintext;
    require(!flow::decryptAesGcm(directDecryptFrame, Bytes(32, '\0'), &plaintext, &error),
            "decryptAesGcm accepted a non-protocol tag length");

    const Bytes shortNonce = makeSyntheticMarconiFrame(36, flow::kAesGcmNonceBytes - 1, 1, flow::kAesGcmTagBytes);
    require(!flow::parseMarconiFrame(shortNonce, &frame, &error), "short AES-GCM nonce was accepted");

    const Bytes shortTag = makeSyntheticMarconiFrame(22, flow::kAesGcmNonceBytes, 1, 1);
    require(!flow::parseMarconiFrame(shortTag, &frame, &error), "short AES-GCM tag was accepted");

    // The field lengths sum to 2^32 + 27, which wraps to 27 in the upstream
    // CiphertextHeader::GetTotalLength() implementation. The actual frame has
    // only 27 content bytes after its CiphertextHeader.
    const Bytes overflowingLength =
        makeSyntheticMarconiFrame(35, flow::kAesGcmNonceBytes, 0xffffffffu, flow::kAesGcmTagBytes);
    require(!flow::parseMarconiFrame(overflowingLength, &frame, &error),
            "overflowing AES-GCM ciphertext length was accepted");
}

void testStreamFrameBoundaries() {
    std::string error;
    const Bytes frame = flow::makeHeartbeatFrame(0, 7, Bytes(32, 'I'), Bytes(32, 'K'), &error);
    require(!frame.empty(), "stream test frame build failed: " + error);
    for (std::size_t split = 0; split < frame.size(); ++split) {
        Bytes pending = frame.substr(0, split);
        Bytes extracted;
        require(!flow::takeOneFrame(&pending, &extracted), "partial stream frame was accepted");
        require(pending == frame.substr(0, split), "partial stream frame was consumed");
        pending += frame.substr(split) + frame + frame.substr(0, 17);
        require(flow::takeOneFrame(&pending, &extracted) && extracted == frame, "first coalesced frame changed");
        require(flow::takeOneFrame(&pending, &extracted) && extracted == frame, "second coalesced frame changed");
        require(!flow::takeOneFrame(&pending, &extracted) && pending == frame.substr(0, 17),
                "trailing incomplete frame was lost");
    }
}

void requireSettingsRow(const flow::SettingsRow& row, const ExpectedSettingsRow& expected, const std::string& label) {
    require(row.isCompact == expected.isCompact, label + " compact mismatch");
    require(row.channel == expected.channel, label + " channel mismatch");
    require(row.keyboardChannel == expected.keyboardChannel, label + " keyboard channel mismatch");
    require(row.hostName == expected.hostName, label + " host mismatch");
    require(row.enabled == expected.enabled, label + " enabled mismatch");
}

void testClipboardPayloadRoundTrips() {
    const Bytes updateBody =
        flow::makeClipboardUpdateBody("desktop-pc", "0123456789abcdef0123456789abcdef", {"text/plain", "text/html"});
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
    require(static_cast<bool>(formatResult), "FormatDataPacket Result payload did not parse: " +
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
    require(parsedFormat.clipboardId == "0123456789abcdef0123456789abcdef", "FormatDataPacket clipboardId mismatch");
    require(parsedFormat.requestId == "fedcba9876543210fedcba9876543210", "FormatDataPacket requestId mismatch");
    require(parsedFormat.formatName == "text/plain", "FormatDataPacket format mismatch");
    require(parsedFormat.data == formatData, "FormatDataPacket data mismatch");

    const Bytes largeText(20 * 1024 * 1024, 't');
    const Bytes largeTextBody = flow::makeFormatDataBody("desktop-pc", "0123456789abcdef0123456789abcdef",
                                                         "large-text-request", "text/plain", largeText);
    const auto largeTextPacket = flow::parseFarsPacketResult(largeTextBody);
    require(static_cast<bool>(largeTextPacket), "large FormatDataPacket body did not parse");
    const auto largeTextResult = flow::parseFormatDataPayloadResult(largeTextPacket.value().payload);
    require(static_cast<bool>(largeTextResult), "large FormatDataPacket text did not decompress");
    require(largeTextResult.value().data == largeText, "large FormatDataPacket text was corrupted");

    const Bytes emptyTextBody = flow::makeFormatDataBody("desktop-pc", "0123456789abcdef0123456789abcdef",
                                                         "empty-text-request", "text/plain", {});
    const auto emptyTextPacket = flow::parseFarsPacketResult(emptyTextBody);
    require(static_cast<bool>(emptyTextPacket), "empty FormatDataPacket body did not parse");
    const auto emptyTextResult = flow::parseFormatDataPayloadResult(emptyTextPacket.value().payload);
    require(static_cast<bool>(emptyTextResult), "empty FormatDataPacket text did not decompress");
    require(emptyTextResult.value().data.empty(), "empty FormatDataPacket text was not preserved");

    Bytes malformedTextBody = flow::makeFormatDataBody("desktop-pc", "0123456789abcdef0123456789abcdef",
                                                       "bad-text-request", "text/plain", "compressed text");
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
    require(parsedGetFormat.requestId == "fedcba9876543210fedcba9876543210", "GetFormatDataPacket requestId mismatch");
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

    const Bytes getFormatFrame = flow::makeGetFormatDataFrame("desktop-pc", "0123456789abcdef0123456789abcdef",
                                                              "fedcba9876543210fedcba9876543210", "text/plain",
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
    require(parsedGetFormat.requestId == "fedcba9876543210fedcba9876543210", "GetFormatData frame requestId mismatch");
    require(parsedGetFormat.formatName == "text/plain", "GetFormatData frame format mismatch");

    const Bytes formatFrame =
        flow::makeFormatDataFrame("desktop-pc", "0123456789abcdef0123456789abcdef", "fedcba9876543210fedcba9876543210",
                                  "text/plain", "clipboard data", sessionKeyId, sessionKey, &error);
    require(!formatFrame.empty(), "FormatData frame build failed: " + error);
    auto [formatClass, formatPayload, formatOwner] = decryptClipboardFrame(formatFrame);
    require(formatClass == "FormatDataPacket", "FormatData frame inner class mismatch");
    require(formatOwner == "desktop-pc", "FormatData frame owner mismatch");
    flow::FormatDataPayload parsedFormat;
    require(flow::parseFormatDataPayload(formatPayload, &parsedFormat), "FormatData frame inner payload parse failed");
    require(parsedFormat.hostName == "desktop-pc", "FormatData frame host mismatch");
    require(parsedFormat.clipboardId == "0123456789abcdef0123456789abcdef", "FormatData frame clipboardId mismatch");
    require(parsedFormat.requestId == "fedcba9876543210fedcba9876543210", "FormatData frame requestId mismatch");
    require(parsedFormat.formatName == "text/plain", "FormatData frame format mismatch");
    require(parsedFormat.data == "clipboard data", "FormatData frame data mismatch");
}

void testFileClipboardPayloadRoundTrips() {
    flow::FileDescriptor descriptor;
    descriptor.fileSystem = flow::FileDescriptor::Windows;
    descriptor.entryType = flow::FileDescriptor::File;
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

    const Bytes getDataBody =
        flow::makeGetFileDataBody("desktop-pc", "clipboard-id", "request-id", descriptor.filePath, descriptor);
    const auto getDataPacket = flow::parseFarsPacketResult(getDataBody);
    require(static_cast<bool>(getDataPacket), "GetFileDataPacket body did not parse");
    auto getData = flow::parseGetFileDataPayloadResult(getDataPacket.value().payload);
    require(static_cast<bool>(getData), "GetFileDataPacket payload did not parse");
    require(getData.value().filePath == descriptor.filePath, "GetFileDataPacket path mismatch");
    require(getData.value().offset == 0 && getData.value().requestedCount == descriptor.fileSize,
            "GetFileDataPacket range mismatch");

    const Bytes content = "hello file data";
    descriptor.fileSize = content.size();
    const Bytes fileDataBody =
        flow::makeFileDataBody("desktop-pc", "clipboard-id", "request-id", descriptor.filePath, descriptor, content);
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
    require(chunk.value().offset == chunkOffset && chunk.value().requestedCount == chunkData.size(),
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
    require(!localRow.isCompact, "SettingsPacket local row must include channel fields");
    require(localRow.channel == 0, "SettingsPacket local channel mismatch");
    require(localRow.keyboardChannel == 1, "SettingsPacket local keyboard channel mismatch");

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
    require(payloadHex.find("0100010100010006b35b42c457360000000000000001") != std::string::npos,
            "default SettingsPacket state blob did not encode local keyboard channel");

    const auto rows = flow::parseSettingsRows(packet.value().payload);
    require(rows.size() == 3, "default SettingsPacket rows count mismatch");
    require(!rows[0].isCompact, "default SettingsPacket local row should be full");
    require(rows[0].channel == 0, "default SettingsPacket local channel mismatch");
    require(rows[0].keyboardChannel == 1, "default SettingsPacket local keyboard channel mismatch");
    require(rows[1].hostName.empty(), "default SettingsPacket gap row host mismatch");
    require(rows[1].channel == 1, "default SettingsPacket gap row channel mismatch");
    require(rows[1].keyboardChannel == 0xffffffffu, "default SettingsPacket gap row keyboard channel mismatch");
    require(rows[2].channel == 2, "default SettingsPacket peer channel mismatch");
    require(rows[2].keyboardChannel == 2, "default SettingsPacket peer keyboard channel mismatch");
}

void testRemoveFromFlowSettingsPacketIsRecognized() {
    constexpr const char* marker = "--remove-from-flow";
    constexpr std::uint32_t removalCounter = 15992;
    const Bytes body = flow::makeRemoveFromFlowSettingsBody(0, 1, removalCounter);
    const auto packet = flow::parseFarsPacketResult(body);
    require(static_cast<bool>(packet), "remove-from-flow SettingsPacket body did not parse");
    require(packet.value().klass == "SettingsPacket", "remove-from-flow packet class mismatch");
    require(flow::settingsCounterFromPayload(packet.value().payload, 0) == removalCounter,
            "remove-from-flow SettingsPacket counter mismatch");

    const auto rows = flow::parseSettingsRows(packet.value().payload);
    require(rows.size() == 3, "remove-from-flow SettingsPacket should preserve all three captured slots");
    require(!rows[0].isCompact && rows[0].channel == 0 && rows[0].keyboardChannel == 0xffffffffu,
            "remove-from-flow full channel-0 row shape mismatch");
    require(rows[0].hostName == marker, "remove-from-flow compact local marker mismatch");
    require(
        !rows[1].isCompact && rows[1].channel == 1 && rows[1].keyboardChannel == flow::unsetSettingsKeyboardChannel(),
        "remove-from-flow channel-1 row shape mismatch");
    require(rows[1].hostName == marker, "remove-from-flow peer marker mismatch");
    require(!rows[2].isCompact && rows[2].channel == 2 &&
                rows[2].keyboardChannel == flow::unsetSettingsKeyboardChannel() && rows[2].hostName.empty(),
            "remove-from-flow trailing empty slot shape mismatch");

    const auto plan = flow::analyzeSettingsReplyPlan(rows, "desktop-pc", 0, "DESKTOP-BHSEAP9", 1);
    require(plan.action == flow::SettingsReplyPlan::Action::RemoveFromFlow,
            "remove-from-flow SettingsPacket was not classified as peer removal");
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

    require(!rows[0].isCompact, "placeholder SettingsPacket local row should be full");
    require(rows[0].channel == 0, "placeholder SettingsPacket compact row channel mismatch");
    require(rows[0].keyboardChannel == 0xffffffffu, "placeholder SettingsPacket first row keyboard mismatch");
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

void testSettingsReplyAcceptsVacantThirdFlowSlot() {
    const std::vector<flow::SettingsRow> observedRows{
        {.isCompact = false, .channel = 0, .keyboardChannel = 0xffffffffu, .hostName = "desktop-pc", .enabled = 1},
        {.isCompact = false, .channel = 1, .keyboardChannel = 0xffffffffu, .hostName = "DESKTOP-BHSEAP9", .enabled = 1},
        {.isCompact = false, .channel = 2, .keyboardChannel = 0xffffffffu, .hostName = "", .enabled = 1},
    };
    // Row topology observed from Windows on 2026-10-18, not a captured payload.
    const auto body = flow::makeSettingsBodyFromTemplateRows(observedRows, "desktop-pc", 0, 0xffffffffu,
                                                             "DESKTOP-BHSEAP9", 1, 0xffffffffu, 15999, true, true);
    const auto packet = flow::parseFarsPacketResult(body);
    require(static_cast<bool>(packet), "vacant-slot Settings body did not parse");
    const auto rows = flow::parseSettingsRows(packet.value().payload);
    require(rows.size() == observedRows.size(), "vacant-slot Settings row count changed");
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto& expected = observedRows[i];
        requireSettingsRow(rows[i],
                           {.isCompact = expected.isCompact,
                            .channel = expected.channel,
                            .keyboardChannel = expected.keyboardChannel,
                            .hostName = expected.hostName,
                            .enabled = expected.enabled},
                           "vacant-slot Settings row " + std::to_string(i));
    }
    const auto plan = flow::analyzeSettingsReplyPlan(rows, "desktop-pc", 0, "DESKTOP-BHSEAP9", 1);
    require(plan.action == flow::SettingsReplyPlan::Action::Reply && plan.peerRowConfirmed && !plan.duplicateLocalRows,
            "vacant third Flow slot blocked the two occupied peer rows");
    require(plan.localChannel.value() == 0 && plan.peerChannel.value() == 1,
            "vacant-slot reply changed occupied Flow channels");
    require(plan.localKeyboardChannel.value() == 1 && plan.peerKeyboardChannel.value() == 1,
            "vacant-slot reply changed existing keyboard channel conversion");

    auto requireIncomplete = [&](const std::vector<flow::SettingsRow>& incomplete, const std::string& label) {
        const auto rejected = flow::analyzeSettingsReplyPlan(incomplete, "desktop-pc", 0, "DESKTOP-BHSEAP9", 1);
        require(rejected.action == flow::SettingsReplyPlan::Action::Defer, label + " should remain incomplete");
    };
    auto incomplete = rows;
    incomplete[0].hostName = "";
    requireIncomplete(incomplete, "missing local host");
    incomplete = rows;
    incomplete[1].hostName = "";
    requireIncomplete(incomplete, "missing peer host");
    incomplete = rows;
    incomplete[1].channel = 2;
    requireIncomplete(incomplete, "peer in the wrong channel");
    incomplete = rows;
    incomplete[1].hostName = "unexpected-host";
    requireIncomplete(incomplete, "wrong peer host");
    incomplete = rows;
    incomplete[2].channel = 1;
    requireIncomplete(incomplete, "blank slot overlapping the peer");
    incomplete = rows;
    incomplete[2].channel = 0xffffffffu;
    requireIncomplete(incomplete, "unset blank slot channel");
    incomplete = rows;
    incomplete[2].channel = 3;
    requireIncomplete(incomplete, "blank slot outside the three Flow channels");
    incomplete = rows;
    incomplete[2].keyboardChannel = 2;
    requireIncomplete(incomplete, "blank slot with an assigned keyboard");
    incomplete = rows;
    incomplete[1].hostName = "--remove";
    requireIncomplete(incomplete, "partial removal marker");
    incomplete = rows;
    incomplete.push_back(rows[0]);
    requireIncomplete(incomplete, "duplicate local row with a blank slot");
}

void testSettingsReplyAcceptsOccupiedThirdFlowSlot() {
    // Sanitized decoded topology from .172 on 2026-11-04, not captured bytes.
    // The Linux keyboard channel is not known to Windows until our reply.
    const std::vector<flow::SettingsRow> observedRows{
        {false, 0, 0xffffffffu, "desktop-pc", 1},
        {false, 1, 1, "DESKTOP-BHSEAP9", 1},
        {false, 2, 2, "dinm1H85271XBC", 1},
    };
    const auto plan = flow::analyzeSettingsReplyPlan(observedRows, "desktop-pc", 0, "DESKTOP-BHSEAP9", 1);
    require(plan.action == flow::SettingsReplyPlan::Action::Reply && plan.peerRowConfirmed && !plan.duplicateLocalRows,
            "occupied third Flow slot blocked confirmation of the observed peer rows");
    require(plan.localChannel.value() == 0 && plan.peerChannel.value() == 1 && plan.peerKeyboardChannel.value() == 1,
            "occupied third-slot reply changed peer channel mapping");
    const auto reply = flow::makeSettingsBodyFromTemplateRows(observedRows, "desktop-pc", 0, 0, "DESKTOP-BHSEAP9", 1, 1,
                                                              16018, true, true);
    const auto decoded = flow::parseFarsPacketResult(reply);
    require(static_cast<bool>(decoded), "occupied third-slot reply did not serialize");
    const auto rows = flow::parseSettingsRows(decoded.value().payload);
    require(rows.size() == 3 && rows[0].channel == 0 && rows[0].keyboardChannel == 0 && rows[2].channel == 2 &&
                rows[2].keyboardChannel == 2 && rows[2].hostName == "dinm1H85271XBC" && rows[2].enabled == 1 &&
                flow::settingsCounterFromPayload(decoded.value().payload, 0) == 16018,
            "reply did not preserve the third peer and explicit keyboard channel zero");
    auto requireUnconfirmed = [&](const auto& incomplete) {
        const auto rejected = flow::analyzeSettingsReplyPlan(incomplete, "desktop-pc", 0, "DESKTOP-BHSEAP9", 1);
        require(rejected.action != flow::SettingsReplyPlan::Action::Reply || !rejected.peerRowConfirmed ||
                    rejected.duplicateLocalRows,
                "malformed occupied-third-slot topology confirmed a peer");
    };
    for (const auto& host : {"", "desktop-pc", "DESKTOP-BHSEAP9", "--remove", "--remove-from-flow"}) {
        auto incomplete = observedRows;
        incomplete[2].hostName = host;
        requireUnconfirmed(incomplete);
    }
    for (const auto channel : {0u, 1u, 3u, 0xffffffffu}) {
        auto incomplete = observedRows;
        incomplete[2].channel = channel;
        requireUnconfirmed(incomplete);
    }
    auto incomplete = observedRows;
    incomplete[2].keyboardChannel = 0xffffffffu;
    requireUnconfirmed(incomplete);
    for (std::size_t i = 0; i < observedRows.size(); ++i) {
        incomplete = observedRows;
        incomplete[i].isCompact = true;
        requireUnconfirmed(incomplete);
    }
    incomplete = observedRows;
    incomplete[1].hostName = "unexpected-host";
    requireUnconfirmed(incomplete);
    incomplete = observedRows;
    incomplete[1].channel = 2;
    requireUnconfirmed(incomplete);
    incomplete = observedRows;
    incomplete[0].hostName = "";
    requireUnconfirmed(incomplete);
    incomplete = observedRows;
    incomplete.push_back(observedRows[0]);
    requireUnconfirmed(incomplete);
    auto mirroredSlots = observedRows;
    mirroredSlots[1].channel = mirroredSlots[1].keyboardChannel = 2;
    mirroredSlots[2].channel = mirroredSlots[2].keyboardChannel = 1;
    const auto mirrored = flow::analyzeSettingsReplyPlan(mirroredSlots, "desktop-pc", 0, "DESKTOP-BHSEAP9", 2);
    require(mirrored.action == flow::SettingsReplyPlan::Action::Reply && mirrored.peerRowConfirmed &&
                mirrored.peerChannel.value() == 2 && mirrored.peerKeyboardChannel.value() == 2,
            "occupied third-slot confirmation depended on peer channel one");
}

void testObservedSettingsCounterExchanges() {
    auto decode = [](const auto& packets) {
        std::vector<std::vector<flow::SettingsRow>> result;
        for (const auto& packet : packets) {
            bool ok = false;
            const auto payload = flow::hexToBytes(packet.payloadHex, &ok);
            require(ok, "Settings counter evidence hex failed");
            require(flow::settingsCounterFromPayload(payload, 0) == packet.counter &&
                        flow::readU32BeAt(payload, 8) == packet.channel,
                    "Settings counter evidence header mismatch");
            result.push_back(flow::parseSettingsRows(payload));
        }
        return result;
    };
    const auto corrected = decode(settings_evidence::reconciliation);
    for (const auto& rows : corrected)
        require(rows.size() == 3 && rows[0].channel == 0 && rows[0].hostName.empty() && rows[1].channel == 1 &&
                    rows[2].channel == 2 && rows[1].hostName == "DESKTOP-BHSEAP9" &&
                    rows[2].hostName == "dinm1H85271XBC",
                "Settings correction evidence topology changed");
    require(corrected[0][1].keyboardChannel == 1 && corrected[0][2].keyboardChannel == 0xffffffffu &&
                corrected[1][1].keyboardChannel == 0xffffffffu && corrected[1][2].keyboardChannel == 2,
            "initial same-counter Settings replies lost their asymmetric keyboard rows");
    for (std::size_t i = 2; i < corrected.size(); ++i)
        require(corrected[i][1].keyboardChannel == 1 && corrected[i][2].keyboardChannel == 2,
                "corrected Settings follow-up did not converge occupied rows");
    const auto& observed = settings_evidence::reconciliation;
    require(observed[0].counter == observed[1].counter && observed[2].counter == observed[3].counter &&
                observed[2].counter == observed[0].counter + 1,
            "observed 1017/1017/1018/1018 sequence changed");

    const auto incremented = decode(settings_evidence::increment);
    for (const auto& rows : incremented)
        require(rows.size() == 3 && !rows[0].isCompact && rows[0].channel == 0 &&
                    rows[0].hostName == "DESKTOP-6JKCGN0" && rows[1].channel == 1 &&
                    rows[1].hostName == "DESKTOP-BHSEAP9" && rows[2].hostName.empty(),
                "incrementing Settings exchange lost its vacant third slot");
    require(incremented[0][1].keyboardChannel == 0xffffffffu && incremented[1][1].keyboardChannel == 1 &&
                settings_evidence::increment[1].counter == settings_evidence::increment[0].counter + 1,
            "observed 15706/15707 response and keyboard correction changed");

    const auto nonAdjacent = decode(settings_evidence::nonAdjacent);
    require(nonAdjacent[0].size() == 3 && nonAdjacent[1].size() == 3, "nonadjacent-counter evidence rows missing");
    for (std::size_t i = 0; i < nonAdjacent[0].size(); ++i) {
        const auto& a = nonAdjacent[0][i];
        const auto& b = nonAdjacent[1][i];
        require(a.isCompact == b.isCompact && a.channel == b.channel && a.keyboardChannel == b.keyboardChannel &&
                    a.hostName == b.hostName && a.enabled == b.enabled,
                "nonadjacent-counter evidence topology differs between request and response");
    }
    require(settings_evidence::nonAdjacent[1].counter != settings_evidence::nonAdjacent[0].counter &&
                settings_evidence::nonAdjacent[1].counter != settings_evidence::nonAdjacent[0].counter + 1,
            "observed Windows response was incorrectly reduced to an echo/+1 rule");
    const auto lower = flow::hexToBytes(settings_evidence::nonAdjacent[0].payloadHex);
    const auto higher = flow::hexToBytes(settings_evidence::nonAdjacent[1].payloadHex);
    require(lower.size() == higher.size(), "nonadjacent-counter payload sizes differ");
    for (std::size_t i = 0; i < lower.size(); ++i) {
        if (i < 8 || i >= 16)
            require(lower[i] == higher[i], "nonadjacent-counter payload differs beyond sender channel/counter");
    }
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
    require(!replyRows[0].isCompact && replyRows[0].keyboardChannel == 1 && replyRows[0].hostName == "desktop-pc",
            "channel-zero template compact local row mismatch");
    require(replyRows[1].channel == 1 && replyRows[1].hostName.empty() && replyRows[1].keyboardChannel == 0xffffffffu,
            "channel-zero template gap row mismatch");
    require(replyRows[2].channel == 2 && replyRows[2].hostName == "dinm1H85271XBC" && replyRows[2].keyboardChannel == 2,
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
    require(
        !replyRows[0].isCompact && replyRows[0].keyboardChannel == 0xffffffffu && replyRows[0].hostName == "desktop-pc",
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

    const Bytes body = flow::makeSettingsBodyFromTemplateRows(rows, "DESKTOP-BHSEAP9", 1, 1, "dinm1H85271XBC", 2, 2,
                                                              15888, true, true);
    auto packet = flow::parseFarsPacketResult(body);
    require(static_cast<bool>(packet), "channel-one template SettingsPacket body did not parse");
    const auto replyRows = flow::parseSettingsRows(packet.value().payload);
    require(replyRows.size() == 3, "channel-one template reply rows count mismatch");
    require(!replyRows[0].isCompact && replyRows[0].hostName == "DESKTOP-6JKCGN0",
            "channel-one template compact peer0 row mismatch");
    require(
        replyRows[1].channel == 1 && replyRows[1].hostName == "DESKTOP-BHSEAP9" && replyRows[1].keyboardChannel == 1,
        "channel-one template local row mismatch");
    require(replyRows[2].channel == 2 && replyRows[2].hostName == "dinm1H85271XBC" && replyRows[2].keyboardChannel == 2,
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
        {.isCompact = false, .channel = 0, .keyboardChannel = 1, .hostName = "DESKTOP-6JKCGN0", .enabled = 1},
        "settled channel-zero local row");
    requireSettingsRow(replyRows[1],
                       {.isCompact = false, .channel = 1, .keyboardChannel = 0xffffffffu, .hostName = "", .enabled = 1},
                       "settled channel-zero gap row");
    requireSettingsRow(
        replyRows[2],
        {.isCompact = false, .channel = 2, .keyboardChannel = 2, .hostName = "dinm1H85271XBC", .enabled = 1},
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
    require(plan.action == flow::SettingsReplyPlan::Action::Reply, "mixed channel-zero placeholder should reply");
    require(plan.localChannel.value() == 0, "mixed channel-zero local channel mismatch");
    require(plan.localKeyboardChannel.value() == 1, "mixed channel-zero local keyboard mismatch");
    require(plan.peerChannel.value() == 2, "mixed channel-zero peer channel mismatch");
    require(plan.peerKeyboardChannel.value() == 2, "mixed channel-zero peer keyboard mismatch");
}

void testTemplateReplyPreservesChannelTwoTopology() {
    // Preserve the existing one-based channel namespace, but not the old,
    // invalid four-row construction. Native version 1 always has three rows.
    const std::vector<flow::SettingsRow> templateRows{
        {.isCompact = false, .channel = 1, .keyboardChannel = 0xffffffffu, .hostName = "", .enabled = 1},
        {.isCompact = false, .channel = 2, .keyboardChannel = 2, .hostName = "desktop-pc", .enabled = 1},
        {.isCompact = false, .channel = 3, .keyboardChannel = 0xffffffffu, .hostName = "dinm1H85271XBC", .enabled = 1},
    };

    const Bytes body = flow::makeSettingsBodyFromTemplateRows(templateRows, "desktop-pc", 2, 2, "dinm1H85271XBC", 3,
                                                              0xffffffffu, 0x3de2, true, true);
    const auto packet = flow::parseFarsPacketResult(body);
    require(static_cast<bool>(packet), "channel-two template SettingsPacket body did not parse");
    const auto replyRows = flow::parseSettingsRows(packet.value().payload);
    require(replyRows.size() == 3, "channel-two template reply rows count mismatch");
    requireSettingsRow(replyRows[0],
                       {.isCompact = false, .channel = 1, .keyboardChannel = 0xffffffffu, .hostName = "", .enabled = 1},
                       "channel-two template gap row");
    requireSettingsRow(replyRows[1],
                       {.isCompact = false, .channel = 2, .keyboardChannel = 2, .hostName = "desktop-pc", .enabled = 1},
                       "channel-two template local row");
    requireSettingsRow(
        replyRows[2],
        {.isCompact = false, .channel = 3, .keyboardChannel = 0xffffffffu, .hostName = "dinm1H85271XBC", .enabled = 1},
        "channel-two template peer row");
}

}  // namespace

int main() {
    flow::setConfiguredKeyboardIdentity(flow::hexToBytes("0006b35b42c45736"));  // Explicit historical fixture.
    bool defaultIdentityOk = false;
    const Bytes defaultIdentity = flow::hexToBytes("0006b0234c477493", &defaultIdentityOk);
    require(defaultIdentityOk, "default identity decode failed");
    ScopedConfiguredDeviceIdentity configuredIdentity(defaultIdentity);

    testMarconiFrameRejectsInvalidLengths();
    testStreamFrameBoundaries();
    testDeviceIdentityFromUniqAndOverride();
    testClipboardPayloadRoundTrips();
    testClipboardFrameRoundTrips();
    testFileClipboardPayloadRoundTrips();
    testDeviceDataInnerFrameRoundTrip();
    testSettingsPacketPreservesExplicitKeyboardChannels();
    testSettingsPacketDefaultsLocalKeyboardChannelForPeerZero();
    testRemoveFromFlowSettingsPacketIsRecognized();
    testPlaceholderSettingsPacketParsesCompactAndFullRows();
    testSettingsReplyAcceptsVacantThirdFlowSlot();
    testSettingsReplyAcceptsOccupiedThirdFlowSlot();
    testObservedSettingsCounterExchanges();
    testX25519RejectsSmallOrderSharedSecret();
    testDiscoveryDatagramParsesObservation();
    testTemplateReplyPreservesChannelZeroTopology();
    testTemplateReplyPreservesNoKeyboardPlaceholder();
    testTemplateReplyPreservesChannelOneTopology();
    testSettledChannelZeroPairingFixture();
    testMixedChannelZeroPlaceholderPeerFixture();
    testTemplateReplyPreservesChannelTwoTopology();
    std::cout << "self-contained protocol tests passed\n";
    return 0;
}
