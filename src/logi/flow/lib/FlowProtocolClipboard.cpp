#include "logi/flow/lib/FlowProtocolInternal.hpp"

#include "thekogans/util/Buffer.h"

namespace logi::flow::lib {
namespace tutil = thekogans::util;
namespace {

Bytes bytesFromBuffer(const tutil::Buffer& buffer) {
    return Bytes(reinterpret_cast<const char*>(buffer.GetReadPtr()), buffer.GetDataAvailableForReading());
}

}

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
    try {
        tutil::TenantReadBuffer reader(tutil::NetworkEndian, payload.data(), payload.size());
        ClipboardUpdatePayload parsed;
        tutil::ui32 sequenceId = 0;
        tutil::SizeT formatCount = 0;
        reader >> sequenceId >> formatCount;
        parsed.sequenceId = sequenceId;
        parsed.formats.reserve(static_cast<std::size_t>(formatCount));
        for (std::size_t i = 0; i < static_cast<std::size_t>(formatCount); ++i) {
            std::string name;
            reader >> name;
            parsed.formats.push_back(std::move(name));
        }
        return parsed;
    } catch (const std::exception& ex) {
        return core::Error(core::ErrorCode::Protocol, ex.what());
    } catch (...) {
        return core::Error(core::ErrorCode::Protocol, "failed to parse ClipboardUpdate payload");
    }
}

bool parseGetFormatDataPayload(const Bytes& payload, std::uint32_t* sequenceId, std::string* formatName) {
    try {
        tutil::TenantReadBuffer reader(tutil::NetworkEndian, payload.data(), payload.size());
        tutil::ui32 parsedSequenceId = 0;
        std::string parsedFormatName;
        reader >> parsedSequenceId >> parsedFormatName;
        if (sequenceId)
            *sequenceId = parsedSequenceId;
        if (formatName)
            *formatName = std::move(parsedFormatName);
        return true;
    } catch (...) {
        return false;
    }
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
    try {
        tutil::TenantReadBuffer reader(tutil::NetworkEndian, payload.data(), payload.size());
        tutil::ui32 sequenceId = 0;
        std::string formatName;
        tutil::SizeT dataLength = 0;
        reader >> sequenceId >> formatName >> dataLength;
        if (dataLength > reader.GetDataAvailableForReading())
            return core::Error(core::ErrorCode::Protocol, "FormatData data truncated");
        const auto* dataPtr = reinterpret_cast<const char*>(reader.GetReadPtr());
        return FormatDataPayload{
            sequenceId,
            std::move(formatName),
            Bytes(dataPtr, static_cast<std::size_t>(dataLength)),
        };
    } catch (const std::exception& ex) {
        return core::Error(core::ErrorCode::Protocol, ex.what());
    } catch (...) {
        return core::Error(core::ErrorCode::Protocol, "failed to parse FormatData payload");
    }
}

Bytes makeClipboardUpdateBody(std::uint32_t sequenceId, const std::vector<std::string>& formatNames) {
    tutil::NetworkBuffer payload(
        sizeof(tutil::ui32) + tutil::SizeT(formatNames.size()).Size() +
        [&]() {
            std::size_t total = 0;
            for (const auto& name : formatNames)
                total += tutil::Serializer::Size(name);
            return total;
        }());
    payload << static_cast<tutil::ui32>(sequenceId) << tutil::SizeT(formatNames.size());
    for (const auto& name : formatNames)
        payload << name;
    return makeFarsPacket("ClipboardUpdatePacket", 1, bytesFromBuffer(payload));
}

Bytes makeFormatDataBody(std::uint32_t sequenceId, const std::string& formatName, const Bytes& data) {
    tutil::NetworkBuffer payload(sizeof(tutil::ui32) + tutil::Serializer::Size(formatName) +
                                 tutil::SizeT(data.size()).Size() + data.size());
    payload << static_cast<tutil::ui32>(sequenceId) << formatName << tutil::SizeT(data.size());
    if (!data.empty())
        payload.Write(data.data(), data.size());
    return makeFarsPacket("FormatDataPacket", 1, bytesFromBuffer(payload));
}

Bytes makeGetFormatDataBody(std::uint32_t sequenceId, const std::string& formatName) {
    tutil::NetworkBuffer payload(sizeof(tutil::ui32) + tutil::Serializer::Size(formatName));
    payload << static_cast<tutil::ui32>(sequenceId) << formatName;
    return makeFarsPacket("GetFormatDataPacket", 1, bytesFromBuffer(payload));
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
    return buildMarconiFrame(sessionKeyId, sessionKey, plaintext, error);
}

Bytes makeGetFormatDataFrame(const std::string& hostName, std::uint32_t sequenceId, const std::string& formatName,
                             const Bytes& sessionKeyId, const Bytes& sessionKey, std::string* error) {
    const Bytes plaintext = makeGlobalClipboardPlaintext(hostName, makeGetFormatDataBody(sequenceId, formatName),
                                                         kClipboardGlobalPad, error);
    if (plaintext.empty())
        return {};
    return buildMarconiFrame(sessionKeyId, sessionKey, plaintext, error);
}

Bytes makeFormatDataFrame(const std::string& hostName, std::uint32_t sequenceId, const std::string& formatName,
                          const Bytes& data, const Bytes& sessionKeyId, const Bytes& sessionKey, std::string* error) {
    const Bytes plaintext = makeGlobalClipboardPlaintext(hostName, makeFormatDataBody(sequenceId, formatName, data),
                                                         kClipboardGlobalPad, error);
    if (plaintext.empty())
        return {};
    return buildMarconiFrame(sessionKeyId, sessionKey, plaintext, error);
}

}  // namespace logi::flow::lib
