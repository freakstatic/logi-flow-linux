#include "logi/flow/lib/FlowProtocolInternal.hpp"

#include "logi/flow/lib/PacketReader.hpp"

namespace logi::flow::lib {

ClipboardPacketKind classifyClipboardPacket(const std::string& farsClass) {
    if (farsClass == "ClipboardUpdatePacket")
        return ClipboardPacketKind::Update;
    if (farsClass == "FormatDataPacket")
        return ClipboardPacketKind::FormatData;
    if (farsClass == "GetFormatDataPacket")
        return ClipboardPacketKind::GetFormatData;
    if (farsClass == "ErrorPacket")
        return ClipboardPacketKind::Error;
    if (farsClass == "FileDescriptorsPacket")
        return ClipboardPacketKind::FileDescriptors;
    if (farsClass == "FileDataPacket")
        return ClipboardPacketKind::FileData;
    if (farsClass == "GetFileDataPacket")
        return ClipboardPacketKind::GetFileData;
    if (farsClass == "GetFileDescriptorsPacket")
        return ClipboardPacketKind::GetFileDescriptors;
    if (farsClass == "GetFolderFileDescriptorsPacket")
        return ClipboardPacketKind::GetFolderFileDescriptors;
    return ClipboardPacketKind::Unknown;
}

bool isClipboardPacket(const std::string& farsClass) {
    return classifyClipboardPacket(farsClass) != ClipboardPacketKind::Unknown;
}

bool parseClipboardUpdatePayload(const Bytes& payload, std::uint32_t* sequenceId, std::vector<std::string>* formats) {
    auto result = parseClipboardUpdatePayloadResult(payload);
    if (!result)
        return false;
    auto parsed = std::move(result.value());
    if (sequenceId)
        *sequenceId = parsed.sequenceId;
    if (formats)
        *formats = std::move(parsed.formats);
    return true;
}

core::Result<ClipboardUpdatePayload> parseClipboardUpdatePayloadResult(const Bytes& payload) {
    PacketReader reader(payload);

    auto sequenceId = reader.readU32Be();
    if (!sequenceId)
        return core::Error(core::ErrorCode::Protocol, "ClipboardUpdate sequence id missing");

    auto formatCount = reader.readEncodedSize();
    if (!formatCount)
        return core::Error(core::ErrorCode::Protocol, "ClipboardUpdate format count invalid");

    ClipboardUpdatePayload parsed;
    parsed.sequenceId = sequenceId.value();
    parsed.formats.reserve(static_cast<std::size_t>(formatCount.value().value));

    for (std::uint64_t i = 0; i < formatCount.value().value; ++i) {
        auto nameLength = reader.readEncodedSize();
        if (!nameLength)
            return core::Error(core::ErrorCode::Protocol, "ClipboardUpdate format name length invalid");
        auto name = reader.readBytes(static_cast<std::size_t>(nameLength.value().value));
        if (!name)
            return core::Error(core::ErrorCode::Protocol, "ClipboardUpdate format name truncated");
        parsed.formats.emplace_back(name.value());
    }

    return parsed;
}

bool parseFormatDataPayload(const Bytes& payload, std::uint32_t* sequenceId, std::string* formatName, Bytes* data) {
    auto result = parseFormatDataPayloadResult(payload);
    if (!result)
        return false;
    auto parsed = std::move(result.value());
    if (sequenceId)
        *sequenceId = parsed.sequenceId;
    if (formatName)
        *formatName = std::move(parsed.formatName);
    if (data)
        *data = std::move(parsed.data);
    return true;
}

core::Result<FormatDataPayload> parseFormatDataPayloadResult(const Bytes& payload) {
    PacketReader reader(payload);

    auto sequenceId = reader.readU32Be();
    if (!sequenceId)
        return core::Error(core::ErrorCode::Protocol, "FormatData sequence id missing");

    auto nameLength = reader.readEncodedSize();
    if (!nameLength)
        return core::Error(core::ErrorCode::Protocol, "FormatData format name length invalid");
    auto name = reader.readBytes(static_cast<std::size_t>(nameLength.value().value));
    if (!name)
        return core::Error(core::ErrorCode::Protocol, "FormatData format name truncated");

    auto dataLength = reader.readEncodedSize();
    if (!dataLength)
        return core::Error(core::ErrorCode::Protocol, "FormatData data length invalid");
    auto data = reader.readBytes(static_cast<std::size_t>(dataLength.value().value));
    if (!data)
        return core::Error(core::ErrorCode::Protocol, "FormatData data truncated");

    return FormatDataPayload{sequenceId.value(), std::string(name.value()), Bytes(data.value())};
}

Bytes makeClipboardUpdateBody(std::uint32_t sequenceId, const std::vector<std::string>& formatNames) {
    Bytes payload;
    appendU32Be(&payload, sequenceId);
    appendSizeT(&payload, formatNames.size());
    for (const auto& name : formatNames) {
        appendSizeT(&payload, name.size());
        payload.append(name);
    }
    return makeFarsPacket("ClipboardUpdatePacket", 1, payload);
}

Bytes makeFormatDataBody(std::uint32_t sequenceId, const std::string& formatName, const Bytes& data) {
    Bytes payload;
    appendU32Be(&payload, sequenceId);
    appendSizeT(&payload, formatName.size());
    payload.append(formatName);
    appendSizeT(&payload, data.size());
    payload.append(data);
    return makeFarsPacket("FormatDataPacket", 1, payload);
}

Bytes makeGetFormatDataBody(std::uint32_t sequenceId, const std::string& formatName) {
    Bytes payload;
    appendU32Be(&payload, sequenceId);
    appendSizeT(&payload, formatName.size());
    payload.append(formatName);
    return makeFarsPacket("GetFormatDataPacket", 1, payload);
}

static Bytes makeGlobalClipboardPlaintext(const std::string& hostName, const Bytes& innerBody, int padLength,
                                          std::string* error) {
    return wrapPacketBody(makeGlobalDataBody(hostName, innerBody), padLength, error);
}

Bytes makeClipboardUpdateFrame(const std::string& hostName, std::uint32_t sequenceId,
                               const std::vector<std::string>& formatNames, const Bytes& sessionKeyId,
                               const Bytes& sessionKey, std::string* error) {
    const Bytes plaintext = makeGlobalClipboardPlaintext(hostName, makeClipboardUpdateBody(sequenceId, formatNames),
                                                         kClipboardGlobalPad, error);
    if (plaintext.empty())
        return {};
    return buildMarconiFrame(sessionKeyId, sessionKey, plaintext, randomBytes(kAesGcmNonceBytes, error), error);
}

Bytes makeFormatDataFrame(const std::string& hostName, std::uint32_t sequenceId, const std::string& formatName,
                          const Bytes& data, const Bytes& sessionKeyId, const Bytes& sessionKey, std::string* error) {
    const Bytes plaintext = makeGlobalClipboardPlaintext(hostName, makeFormatDataBody(sequenceId, formatName, data),
                                                         kClipboardGlobalPad, error);
    if (plaintext.empty())
        return {};
    return buildMarconiFrame(sessionKeyId, sessionKey, plaintext, randomBytes(kAesGcmNonceBytes, error), error);
}

}  // namespace logi::flow::lib
