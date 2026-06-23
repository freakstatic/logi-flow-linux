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

bool parseClipboardUpdatePayload(const Bytes& payload, std::string* hostName, std::string* clipboardId,
                                 std::vector<std::string>* formats) {
    auto result = parseClipboardUpdatePayloadResult(payload);
    if (!result)
        return false;
    auto parsed = std::move(result.value());
    if (hostName)
        *hostName = std::move(parsed.hostName);
    if (clipboardId)
        *clipboardId = std::move(parsed.clipboardId);
    if (formats)
        *formats = std::move(parsed.formats);
    return true;
}

bool parseClipboardUpdatePayload(const Bytes& payload, ClipboardUpdatePayload* parsed) {
    auto result = parseClipboardUpdatePayloadResult(payload);
    if (!result)
        return false;
    if (parsed)
        *parsed = std::move(result.value());
    return true;
}

core::Result<ClipboardUpdatePayload> parseClipboardUpdatePayloadResult(const Bytes& payload) {
    try {
        tutil::TenantReadBuffer reader(tutil::NetworkEndian, payload.data(), payload.size());
        ClipboardUpdatePayload parsed;
        tutil::SizeT formatCount = 0;
        reader >> parsed.hostName >> parsed.clipboardId >> formatCount;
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

bool parseGetFormatDataPayload(const Bytes& payload, std::string* hostName, std::string* clipboardId,
                                std::string* requestId, std::string* formatName) {
    try {
        tutil::TenantReadBuffer reader(tutil::NetworkEndian, payload.data(), payload.size());
        std::string parsedHostName, parsedClipboardId, parsedRequestId, parsedFormatName;
        reader >> parsedHostName >> parsedClipboardId >> parsedRequestId >> parsedFormatName;
        if (hostName)
            *hostName = std::move(parsedHostName);
        if (clipboardId)
            *clipboardId = std::move(parsedClipboardId);
        if (requestId)
            *requestId = std::move(parsedRequestId);
        if (formatName)
            *formatName = std::move(parsedFormatName);
        return true;
    } catch (...) {
        return false;
    }
}

bool parseGetFormatDataPayload(const Bytes& payload, GetFormatDataPayload* parsed) {
    std::string hostName, clipboardId, requestId, formatName;
    if (!parseGetFormatDataPayload(payload, &hostName, &clipboardId, &requestId, &formatName))
        return false;
    if (parsed) {
        parsed->hostName = std::move(hostName);
        parsed->clipboardId = std::move(clipboardId);
        parsed->requestId = std::move(requestId);
        parsed->formatName = std::move(formatName);
    }
    return true;
}

bool parseFormatDataPayload(const Bytes& payload, std::string* hostName, std::string* clipboardId,
                            std::string* requestId, std::string* formatName, Bytes* data) {
    auto result = parseFormatDataPayloadResult(payload);
    if (!result)
        return false;
    auto parsed = std::move(result.value());
    if (hostName)
        *hostName = std::move(parsed.hostName);
    if (clipboardId)
        *clipboardId = std::move(parsed.clipboardId);
    if (requestId)
        *requestId = std::move(parsed.requestId);
    if (formatName)
        *formatName = std::move(parsed.formatName);
    if (data)
        *data = std::move(parsed.data);
    return true;
}

bool parseFormatDataPayload(const Bytes& payload, FormatDataPayload* parsed) {
    auto result = parseFormatDataPayloadResult(payload);
    if (!result)
        return false;
    if (parsed)
        *parsed = std::move(result.value());
    return true;
}

core::Result<FormatDataPayload> parseFormatDataPayloadResult(const Bytes& payload) {
    try {
        tutil::TenantReadBuffer reader(tutil::NetworkEndian, payload.data(), payload.size());
        FormatDataPayload parsed;
        tutil::SizeT dataLength = 0;
        reader >> parsed.hostName >> parsed.clipboardId >> parsed.requestId >> parsed.formatName >> dataLength;
        if (dataLength > reader.GetDataAvailableForReading())
            return core::Error(core::ErrorCode::Protocol, "FormatData data truncated");
        const auto* dataPtr = reinterpret_cast<const char*>(reader.GetReadPtr());
        parsed.data = Bytes(dataPtr, static_cast<std::size_t>(dataLength));
        return parsed;
    } catch (const std::exception& ex) {
        return core::Error(core::ErrorCode::Protocol, ex.what());
    } catch (...) {
        return core::Error(core::ErrorCode::Protocol, "failed to parse FormatData payload");
    }
}

Bytes makeClipboardUpdateBody(const std::string& hostName, const std::string& clipboardId,
                               const std::vector<std::string>& formatNames) {
    tutil::NetworkBuffer payload(
        tutil::Serializer::Size(hostName) + tutil::Serializer::Size(clipboardId) +
        tutil::SizeT(formatNames.size()).Size() +
        [&]() {
            std::size_t total = 0;
            for (const auto& name : formatNames)
                total += tutil::Serializer::Size(name);
            return total;
        }());
    payload << hostName << clipboardId << tutil::SizeT(formatNames.size());
    for (const auto& name : formatNames)
        payload << name;
    return makeFarsPacket("ClipboardUpdatePacket", 1, bytesFromBuffer(payload));
}

Bytes makeFormatDataBody(const std::string& hostName, const std::string& clipboardId, const std::string& requestId,
                         const std::string& formatName, const Bytes& data) {
    tutil::NetworkBuffer payload(tutil::Serializer::Size(hostName) + tutil::Serializer::Size(clipboardId) +
                                 tutil::Serializer::Size(requestId) + tutil::Serializer::Size(formatName) +
                                 tutil::SizeT(data.size()).Size() + data.size());
    payload << hostName << clipboardId << requestId << formatName << tutil::SizeT(data.size());
    if (!data.empty())
        payload.Write(data.data(), data.size());
    return makeFarsPacket("FormatDataPacket", 1, bytesFromBuffer(payload));
}

Bytes makeGetFormatDataBody(const std::string& hostName, const std::string& clipboardId, const std::string& requestId,
                            const std::string& formatName) {
    tutil::NetworkBuffer payload(tutil::Serializer::Size(hostName) + tutil::Serializer::Size(clipboardId) +
                                 tutil::Serializer::Size(requestId) + tutil::Serializer::Size(formatName));
    payload << hostName << clipboardId << requestId << formatName;
    return makeFarsPacket("GetFormatDataPacket", 1, bytesFromBuffer(payload));
}

static Bytes makeGlobalClipboardPlaintext(const std::string& hostName, const Bytes& innerBody, int padLength,
                                          std::string* error) {
    return wrapPacketBody(makeGlobalDataBody(hostName, innerBody), padLength, error);
}

Bytes makeClipboardUpdateFrame(const std::string& hostName, const std::string& clipboardId,
                               const std::vector<std::string>& formatNames, const Bytes& sessionKeyId,
                               const Bytes& sessionKey, std::string* error) {
    const Bytes plaintext = makeGlobalClipboardPlaintext(hostName, makeClipboardUpdateBody(hostName, clipboardId, formatNames),
                                                         kClipboardGlobalPad, error);
    if (plaintext.empty())
        return {};
    return buildMarconiFrame(sessionKeyId, sessionKey, plaintext, error);
}

Bytes makeGetFormatDataFrame(const std::string& hostName, const std::string& clipboardId, const std::string& requestId,
                             const std::string& formatName, const Bytes& sessionKeyId, const Bytes& sessionKey,
                             std::string* error) {
    const Bytes plaintext = makeGlobalClipboardPlaintext(
        hostName, makeGetFormatDataBody(hostName, clipboardId, requestId, formatName), kClipboardGlobalPad, error);
    if (plaintext.empty())
        return {};
    return buildMarconiFrame(sessionKeyId, sessionKey, plaintext, error);
}

Bytes makeFormatDataFrame(const std::string& hostName, const std::string& clipboardId, const std::string& requestId,
                          const std::string& formatName, const Bytes& data, const Bytes& sessionKeyId,
                          const Bytes& sessionKey, std::string* error) {
    const Bytes plaintext = makeGlobalClipboardPlaintext(
        hostName, makeFormatDataBody(hostName, clipboardId, requestId, formatName, data), kClipboardGlobalPad, error);
    if (plaintext.empty())
        return {};
    return buildMarconiFrame(sessionKeyId, sessionKey, plaintext, error);
}

}  // namespace logi::flow::lib
