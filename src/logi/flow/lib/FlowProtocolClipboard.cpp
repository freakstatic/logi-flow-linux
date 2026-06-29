#include "logi/flow/lib/ClipboardInflate.hpp"
#include "logi/flow/lib/FlowProtocolInternal.hpp"
#include "thekogans/util/Buffer.h"

namespace logi::flow::lib {
namespace tutil = thekogans::util;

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
        // Clamp to a reasonable maximum to prevent unbounded allocation from
        // a crafted packet with a huge formatCount.
        constexpr std::size_t kMaxFormatCount = 64;
        if (static_cast<std::size_t>(formatCount) > kMaxFormatCount)
            return core::Error(core::ErrorCode::Protocol, "ClipboardUpdate formatCount exceeds maximum");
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
        return core::Error(core::ErrorCode::Protocol, currentExceptionMessage());
    }
}

bool parseGetFormatDataPayload(const Bytes& payload, std::string* hostName, std::string* clipboardId,
                               std::string* requestId, std::string* formatName) {
    try {
        tutil::TenantReadBuffer reader(tutil::NetworkEndian, payload.data(), payload.size());
        std::string parsedHostName;
        std::string parsedClipboardId;
        std::string parsedRequestId;
        std::string parsedFormatName;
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
    std::string hostName;
    std::string clipboardId;
    std::string requestId;
    std::string formatName;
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
        reader >> parsed.hostName >> parsed.clipboardId >> parsed.requestId >> parsed.formatName;
        // Windows FormatData wraps the data payload in a DefaultAllocator container
        // mirroring the GlobalData layout.  After formatName we have:
        //   \x02  SizeT(dataLength)
        //   \x01  SizeT(allocatorLength)
        //   SizeT(allocatorNameLength)   <-- 0x21 == 16
        //   "DefaultAllocator"
        //   <dataLength bytes of payload (typically zlib-compressed)>
        tutil::ui8 marker1 = 0;
        tutil::SizeT dataLength = 0;
        tutil::ui8 marker2 = 0;
        tutil::SizeT allocatorLength = 0;
        tutil::SizeT allocatorNameLength = 0;
        reader >> marker1 >> dataLength >> marker2 >> allocatorLength >> allocatorNameLength;
        if (marker1 != 0x02)
            return core::Error(core::ErrorCode::Protocol, "FormatData data wrapper marker1 invalid");
        if (marker2 != 0x01)
            return core::Error(core::ErrorCode::Protocol, "FormatData data wrapper marker2 invalid");
        if (allocatorNameLength > reader.GetDataAvailableForReading())
            return core::Error(core::ErrorCode::Protocol, "FormatData allocator name truncated");
        std::string allocatorName;
        allocatorName.resize(static_cast<std::size_t>(allocatorNameLength));
        if (allocatorNameLength > 0) {
            if (reader.Read(allocatorName.data(), static_cast<std::size_t>(allocatorNameLength)) !=
                static_cast<std::size_t>(allocatorNameLength))
                return core::Error(core::ErrorCode::Protocol, "FormatData allocator name truncated");
        }
        if (dataLength > reader.GetDataAvailableForReading())
            return core::Error(core::ErrorCode::Protocol, "FormatData data truncated");
        const auto* dataPtr = reinterpret_cast<const char*>(reader.GetReadPtr());
        parsed.data = Bytes(dataPtr, static_cast<std::size_t>(dataLength));
        // Windows Logi Options+ FormatDataPacket text payloads arrive
        // zlib-compressed.  Inflate here so consumers get plain UTF-8 text.
        if (parsed.formatName == "text/plain" || parsed.formatName.starts_with("text/")) {
            Bytes inflated = inflateClipboardPayload(parsed.data);
            if (!inflated.empty())
                parsed.data = std::move(inflated);
        }
        return parsed;
    } catch (const std::exception& ex) {
        return core::Error(core::ErrorCode::Protocol, ex.what());
    } catch (...) {
        return core::Error(core::ErrorCode::Protocol, currentExceptionMessage());
    }
}

Bytes makeClipboardUpdateBody(const std::string& hostName, const std::string& clipboardId,
                              const std::vector<std::string>& formatNames) {
    tutil::NetworkBuffer payload(tutil::Serializer::Size(hostName) + tutil::Serializer::Size(clipboardId) +
                                 tutil::SizeT(formatNames.size()).Size() + [&]() {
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
    // Windows Logi Options+ expects text/* FormatDataPacket payloads to be
    // zlib-compressed (78 9c header + Adler32 trailer), matching what it
    // sends us.  Compress here so the peer can decompress correctly.
    Bytes payloadData = data;
    if (formatName == "text/plain" || formatName.starts_with("text/")) {
        Bytes compressed = deflateClipboardPayload(data);
        if (!compressed.empty())
            payloadData = std::move(compressed);
    }
    const std::size_t dataSize = payloadData.size();
    tutil::NetworkBuffer payload(tutil::Serializer::Size(hostName) + tutil::Serializer::Size(clipboardId) +
                                 tutil::Serializer::Size(requestId) + tutil::Serializer::Size(formatName) +
                                 sizeof(tutil::ui8) + tutil::SizeT(dataSize).Size() + sizeof(tutil::ui8) +
                                 tutil::SizeT(dataSize).Size() + tutil::SizeT(kDefaultAllocator.size()).Size() +
                                 kDefaultAllocator.size() + dataSize);
    payload << hostName << clipboardId << requestId << formatName;
    payload << static_cast<tutil::ui8>(0x02) << tutil::SizeT(dataSize) << static_cast<tutil::ui8>(0x01)
            << tutil::SizeT(dataSize) << tutil::SizeT(kDefaultAllocator.size());
    payload.Write(kDefaultAllocator.data(), kDefaultAllocator.size());
    if (!payloadData.empty())
        payload.Write(payloadData.data(), payloadData.size());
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
    const Bytes plaintext = makeGlobalClipboardPlaintext(
        hostName, makeClipboardUpdateBody(hostName, clipboardId, formatNames), kClipboardGlobalPad, error);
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
