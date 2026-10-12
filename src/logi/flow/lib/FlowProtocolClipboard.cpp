#include "logi/flow/lib/ClipboardInflate.hpp"
#include "logi/flow/lib/FlowProtocolInternal.hpp"
#include "thekogans/util/Buffer.h"

#include <limits>

namespace logi::flow::lib {
namespace tutil = thekogans::util;

namespace {

bool hasSupportedZlibHeader(const Bytes& data) {
    if (data.size() < 8 || static_cast<unsigned char>(data[0]) != 0x78)
        return false;
    const auto second = static_cast<unsigned char>(data[1]);
    return second == 0x9c || second == 0xda || second == 0x01 || second == 0x5e;
}

}  // namespace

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
        if (reader.GetDataAvailableForReading() != 0)
            return core::Error(core::ErrorCode::Protocol, "ClipboardUpdate has trailing payload bytes");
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
        if (allocatorName != kDefaultAllocator)
            return core::Error(core::ErrorCode::Protocol, "FormatData allocator is unsupported");
        if (dataLength > reader.GetDataAvailableForReading())
            return core::Error(core::ErrorCode::Protocol, "FormatData data truncated");
        if (dataLength != reader.GetDataAvailableForReading())
            return core::Error(core::ErrorCode::Protocol, "FormatData has trailing payload bytes");
        const auto* dataPtr = reinterpret_cast<const char*>(reader.GetReadPtr());
        parsed.data = Bytes(dataPtr, static_cast<std::size_t>(dataLength));
        // Windows Logi Options+ FormatDataPacket text payloads arrive
        // zlib-compressed.  Inflate here so consumers get plain UTF-8 text.
        if ((parsed.formatName == "text/plain" || parsed.formatName.starts_with("text/")) &&
            hasSupportedZlibHeader(parsed.data)) {
            auto inflated = inflateClipboardPayloadChecked(parsed.data, kMaxClipboardTextSize);
            if (!inflated)
                return core::Error(core::ErrorCode::Protocol,
                                   "FormatData text decompression failed or exceeds the size limit");
            parsed.data = std::move(*inflated);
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

// --- File clipboard packet parsers ---

namespace {

/// Serialize a FileDescriptor into a FARS!Directory::Entry packet.
Bytes makeDirectoryEntryBody(const FileDescriptor& desc) {
    tutil::NetworkBuffer entry(sizeof(tutil::ui8) * 2 + tutil::Serializer::Size(desc.fileName) + sizeof(tutil::ui32) +
                               sizeof(tutil::ui64) * 3 + tutil::SizeT(desc.fileSize).Size());
    entry << static_cast<tutil::ui8>(desc.flags) << static_cast<tutil::ui8>(desc.hasEntry);
    entry << desc.fileName;
    entry << static_cast<tutil::ui32>(desc.attributes);
    entry << static_cast<tutil::ui64>(desc.creationTime);
    entry << static_cast<tutil::ui64>(desc.lastWriteTime);
    entry << static_cast<tutil::ui64>(desc.lastAccessTime);
    entry << tutil::SizeT(desc.fileSize);
    // Wrap in a FARS!Directory::Entry packet — the Windows peer expects
    // the entry to be a nested FARS packet, not raw entry data.
    return makeFarsPacket("Directory::Entry", 1, bytesFromBuffer(entry));
}

/// Parse a FARS!Directory::Entry from a payload at the given position.
/// Returns the parsed FileDescriptor and the position after the entry.
std::optional<std::pair<FileDescriptor, std::size_t>> parseDirectoryEntry(const Bytes& payload, std::size_t pos) {
    if (pos > payload.size() || payload.size() - pos < 4 || payload.substr(pos, 4) != "FARS")
        return std::nullopt;
    try {
        tutil::TenantReadBuffer headerReader(tutil::NetworkEndian, payload.data() + pos + 4, payload.size() - pos - 4);
        tutil::SerializableHeader header;
        headerReader >> header;
        if (header.type != "Directory::Entry" || header.version != 1 ||
            header.size > headerReader.GetDataAvailableForReading())
            return std::nullopt;

        const std::size_t packetSize = 4 + static_cast<std::size_t>(headerReader.GetDataConsumed()) +
                                       static_cast<std::size_t>(header.size);
        const auto* entryPayload = reinterpret_cast<const char*>(headerReader.GetReadPtr());
        tutil::TenantReadBuffer reader(tutil::NetworkEndian, entryPayload, static_cast<std::size_t>(header.size));
        FileDescriptor desc;
        reader >> desc.flags >> desc.hasEntry;
        reader >> desc.fileName;
        tutil::ui32 attributes = 0;
        tutil::ui64 creationTime = 0, lastWriteTime = 0, lastAccessTime = 0;
        reader >> attributes >> creationTime >> lastWriteTime >> lastAccessTime;
        desc.attributes = attributes;
        desc.creationTime = creationTime;
        desc.lastWriteTime = lastWriteTime;
        desc.lastAccessTime = lastAccessTime;
        tutil::SizeT fileSize = 0;
        reader >> fileSize;
        desc.fileSize = fileSize;
        if (reader.GetDataAvailableForReading() != 0 || desc.fileName.empty() || desc.fileName.size() > 4096 ||
            desc.fileName.find('\0') != std::string::npos || desc.flags > 1 || desc.hasEntry != 1)
            return std::nullopt;
        return std::make_pair(std::move(desc), pos + packetSize);
    } catch (...) {
        return std::nullopt;
    }
}

}  // namespace

core::Result<FileDescriptorsPayload> parseFileDescriptorsPayloadResult(const Bytes& payload) {
    try {
        tutil::TenantReadBuffer reader(tutil::NetworkEndian, payload.data(), payload.size());
        FileDescriptorsPayload parsed;
        reader >> parsed.hostName >> parsed.clipboardId >> parsed.requestId;
        tutil::SizeT count = 0;
        reader >> count;
        if (count > kMaxClipboardFileCount)
            return core::Error(core::ErrorCode::Protocol, "FileDescriptors count exceeds maximum");
        std::uint64_t totalFileSize = 0;
        for (std::size_t i = 0; i < static_cast<std::size_t>(count); ++i) {
            // Read file path string
            std::string filePath;
            reader >> filePath;
            if (filePath.empty() || filePath.size() > 4096 || filePath.find('\0') != std::string::npos)
                return core::Error(core::ErrorCode::Protocol, "FileDescriptors path is invalid");
            // Read nested FARS!Directory::Entry
            std::size_t consumed = static_cast<std::size_t>(reader.GetDataConsumed());
            auto entry = parseDirectoryEntry(payload, consumed);
            if (!entry)
                return core::Error(core::ErrorCode::Protocol, "FileDescriptors: failed to parse Directory::Entry");
            if (entry->first.fileSize > kMaxClipboardFileSize ||
                entry->first.fileSize > kMaxClipboardTransferSize - totalFileSize)
                return core::Error(core::ErrorCode::Protocol, "FileDescriptors total size exceeds maximum");
            totalFileSize += entry->first.fileSize;
            entry->first.filePath = filePath;  // Store the full path for GetFileDataPacket
            parsed.descriptors.push_back(entry->first);
            // Advance reader past the entry
            std::size_t entryEnd = entry->second;
            std::size_t toSkip = entryEnd - consumed;
            if (toSkip > 0) {
                std::string skip;
                skip.resize(toSkip);
                reader.Read(skip.data(), toSkip);
            }
        }
        if (reader.GetDataAvailableForReading() != 0)
            return core::Error(core::ErrorCode::Protocol, "FileDescriptors has trailing payload bytes");
        return parsed;
    } catch (const std::exception& ex) {
        return core::Error(core::ErrorCode::Protocol, ex.what());
    } catch (...) {
        return core::Error(core::ErrorCode::Protocol, currentExceptionMessage());
    }
}

core::Result<GetFileDescriptorsPayload> parseGetFileDescriptorsPayloadResult(const Bytes& payload) {
    try {
        tutil::TenantReadBuffer reader(tutil::NetworkEndian, payload.data(), payload.size());
        GetFileDescriptorsPayload parsed;
        reader >> parsed.hostName >> parsed.clipboardId >> parsed.requestId;
        if (reader.GetDataAvailableForReading() == 1) {
            tutil::ui8 flags = 0;
            reader >> flags;
            if (flags != 0)
                return core::Error(core::ErrorCode::Protocol, "GetFileDescriptors flags are unsupported");
        }
        if (reader.GetDataAvailableForReading() != 0)
            return core::Error(core::ErrorCode::Protocol, "GetFileDescriptors has trailing payload bytes");
        return parsed;
    } catch (const std::exception& ex) {
        return core::Error(core::ErrorCode::Protocol, ex.what());
    } catch (...) {
        return core::Error(core::ErrorCode::Protocol, currentExceptionMessage());
    }
}

core::Result<GetFileDataPayload> parseGetFileDataPayloadResult(const Bytes& payload) {
    try {
        tutil::TenantReadBuffer reader(tutil::NetworkEndian, payload.data(), payload.size());
        GetFileDataPayload parsed;
        reader >> parsed.hostName >> parsed.clipboardId >> parsed.requestId;
        reader >> parsed.filePath;
        // Parse nested FARS!Directory::Entry
        std::size_t consumed = static_cast<std::size_t>(reader.GetDataConsumed());
        auto entry = parseDirectoryEntry(payload, consumed);
        if (!entry)
            return core::Error(core::ErrorCode::Protocol, "GetFileData: failed to parse Directory::Entry");
        parsed.descriptor = entry->first;
        const std::size_t toSkip = entry->second - consumed;
        if (toSkip > 0) {
            std::string skip(toSkip, '\0');
            if (reader.Read(skip.data(), toSkip) != toSkip)
                return core::Error(core::ErrorCode::Protocol, "GetFileData: truncated Directory::Entry");
        }
        tutil::ui64 offset = 0;
        tutil::ui32 totalSize = 0;
        reader >> offset >> totalSize;
        parsed.offset = offset;
        parsed.totalSize = totalSize;
        if (parsed.filePath.empty() || parsed.filePath.size() > 4096 ||
            parsed.filePath.find('\0') != std::string::npos ||
            parsed.descriptor.fileSize > kMaxClipboardFileSize)
            return core::Error(core::ErrorCode::Protocol, "GetFileData: invalid path or file size");
        if (parsed.totalSize != parsed.descriptor.fileSize || parsed.offset > parsed.totalSize ||
            reader.GetDataAvailableForReading() != 0)
            return core::Error(core::ErrorCode::Protocol, "GetFileData: invalid range");
        return parsed;
    } catch (const std::exception& ex) {
        return core::Error(core::ErrorCode::Protocol, ex.what());
    } catch (...) {
        return core::Error(core::ErrorCode::Protocol, currentExceptionMessage());
    }
}

core::Result<FileDataPayload> parseFileDataPayloadResult(const Bytes& payload) {
    try {
        tutil::TenantReadBuffer reader(tutil::NetworkEndian, payload.data(), payload.size());
        FileDataPayload parsed;
        reader >> parsed.hostName >> parsed.clipboardId >> parsed.requestId;
        reader >> parsed.filePath;
        // Parse nested FARS!Directory::Entry
        std::size_t consumed = static_cast<std::size_t>(reader.GetDataConsumed());
        auto entry = parseDirectoryEntry(payload, consumed);
        if (!entry)
            return core::Error(core::ErrorCode::Protocol, "FileData: failed to parse Directory::Entry");
        parsed.descriptor = entry->first;
        // Advance reader past the entry
        std::size_t entryEnd = entry->second;
        std::size_t toSkip = entryEnd - consumed;
        if (toSkip > 0) {
            std::string skip;
            skip.resize(toSkip);
            reader.Read(skip.data(), toSkip);
        }
        // Read u64 BE offset + u32 BE totalSize
        tutil::ui64 offset = 0;
        tutil::ui32 totalSize = 0;
        reader >> offset >> totalSize;
        parsed.offset = offset;
        parsed.totalSize = totalSize;
        if (parsed.totalSize > kMaxClipboardFileSize)
            return core::Error(core::ErrorCode::Protocol, "FileData size exceeds maximum");
        if (parsed.descriptor.fileSize != parsed.totalSize)
            return core::Error(core::ErrorCode::Protocol, "FileData descriptor size mismatch");
        if (parsed.filePath.empty() || parsed.filePath.size() > 4096 ||
            parsed.filePath.find('\0') != std::string::npos)
            return core::Error(core::ErrorCode::Protocol, "FileData path is invalid");
        if (parsed.offset > parsed.totalSize)
            return core::Error(core::ErrorCode::Protocol, "FileData offset exceeds total size");
        const std::uint64_t remainingSize = parsed.totalSize - parsed.offset;
        // Read DefaultAllocator wrapper: \x02 SizeT(dataLen) \x01 SizeT(allocLen) SizeT(16) "DefaultAllocator" <data>
        tutil::ui8 marker1 = 0, marker2 = 0;
        tutil::SizeT dataLen = 0, allocLen = 0, allocNameLen = 0;
        reader >> marker1 >> dataLen >> marker2 >> allocLen >> allocNameLen;
        if (marker1 != 0x02 || marker2 != 0x01)
            return core::Error(core::ErrorCode::Protocol, "FileData: invalid allocator wrapper markers");
        if (allocNameLen > reader.GetDataAvailableForReading())
            return core::Error(core::ErrorCode::Protocol, "FileData: allocator name truncated");
        std::string allocatorName;
        allocatorName.resize(static_cast<std::size_t>(allocNameLen));
        if (allocNameLen > 0 && reader.Read(allocatorName.data(), static_cast<std::size_t>(allocNameLen)) != allocNameLen)
            return core::Error(core::ErrorCode::Protocol, "FileData: allocator name truncated");
        if (allocatorName != kDefaultAllocator)
            return core::Error(core::ErrorCode::Protocol, "FileData: unsupported allocator");
        // Read compressed data
        if (dataLen > reader.GetDataAvailableForReading())
            return core::Error(core::ErrorCode::Protocol, "FileData: data truncated");
        if (dataLen != reader.GetDataAvailableForReading())
            return core::Error(core::ErrorCode::Protocol, "FileData has trailing payload bytes");
        const auto* dataPtr = reinterpret_cast<const char*>(reader.GetReadPtr());
        Bytes compressedData(dataPtr, static_cast<std::size_t>(dataLen));
        // Data from the Windows peer is zlib-compressed. Treat malformed or
        // over-limit zlib as a protocol error rather than saving the compressed
        // bytes as if they were the original file.
        if (hasSupportedZlibHeader(compressedData)) {
            auto inflated = inflateClipboardPayloadChecked(compressedData, static_cast<std::size_t>(remainingSize));
            if (!inflated)
                return core::Error(core::ErrorCode::Protocol, "FileData: decompression failed");
            parsed.data = std::move(*inflated);
        } else {
            if (compressedData.size() > remainingSize)
                return core::Error(core::ErrorCode::Protocol, "FileData: raw data exceeds total size");
            parsed.data = std::move(compressedData);
        }
        return parsed;
    } catch (const std::exception& ex) {
        return core::Error(core::ErrorCode::Protocol, ex.what());
    } catch (...) {
        return core::Error(core::ErrorCode::Protocol, currentExceptionMessage());
    }
}

core::Result<ErrorPayload> parseErrorPayloadResult(const Bytes& payload) {
    try {
        tutil::TenantReadBuffer reader(tutil::NetworkEndian, payload.data(), payload.size());
        ErrorPayload parsed;
        reader >> parsed.hostName >> parsed.clipboardId >> parsed.requestId;
        // Remaining bytes are the error message (may contain raw bytes)
        std::size_t remaining = reader.GetDataAvailableForReading();
        if (remaining > 0) {
            const auto* ptr = reinterpret_cast<const char*>(reader.GetReadPtr());
            parsed.message.assign(ptr, remaining);
        }
        return parsed;
    } catch (const std::exception& ex) {
        return core::Error(core::ErrorCode::Protocol, ex.what());
    } catch (...) {
        return core::Error(core::ErrorCode::Protocol, currentExceptionMessage());
    }
}

// --- File clipboard packet builders ---

Bytes makeFileDescriptorsBody(const std::string& hostName, const std::string& clipboardId, const std::string& requestId,
                              const std::vector<FileDescriptor>& descriptors) {
    if (descriptors.size() > kMaxClipboardFileCount)
        return {};
    // Calculate total size
    std::size_t totalSize = tutil::Serializer::Size(hostName) + tutil::Serializer::Size(clipboardId) +
                            tutil::Serializer::Size(requestId) + tutil::SizeT(descriptors.size()).Size();
    std::uint64_t totalFileSize = 0;
    for (const auto& desc : descriptors) {
        const std::string& wirePath = desc.filePath.empty() ? desc.fileName : desc.filePath;
        if (desc.fileSize > kMaxClipboardFileSize || desc.fileSize > kMaxClipboardTransferSize - totalFileSize ||
            desc.fileName.empty() || desc.fileName.size() > 4096 || wirePath.empty() || wirePath.size() > 4096 ||
            desc.fileName.find('\0') != std::string::npos || wirePath.find('\0') != std::string::npos ||
            desc.flags > 1 || desc.hasEntry != 1)
            return {};
        totalFileSize += desc.fileSize;
        totalSize += tutil::Serializer::Size(wirePath) + makeDirectoryEntryBody(desc).size();
    }
    tutil::NetworkBuffer payload(totalSize);
    payload << hostName << clipboardId << requestId << tutil::SizeT(descriptors.size());
    for (const auto& desc : descriptors) {
        payload << (desc.filePath.empty() ? desc.fileName : desc.filePath);
        Bytes entryBody = makeDirectoryEntryBody(desc);
        payload.Write(entryBody.data(), entryBody.size());
    }
    return makeFarsPacket("FileDescriptorsPacket", 1, bytesFromBuffer(payload));
}

Bytes makeGetFileDescriptorsBody(const std::string& hostName, const std::string& clipboardId,
                                 const std::string& requestId) {
    tutil::NetworkBuffer payload(tutil::Serializer::Size(hostName) + tutil::Serializer::Size(clipboardId) +
                                 tutil::Serializer::Size(requestId) + sizeof(tutil::ui8));
    payload << hostName << clipboardId << requestId;
    // Trailing u8 flag (0 = false).  The Windows peer expects this byte;
    // omitting it causes the connection to close.
    payload << static_cast<tutil::ui8>(0);
    return makeFarsPacket("GetFileDescriptorsPacket", 1, bytesFromBuffer(payload));
}

Bytes makeGetFileDataBody(const std::string& hostName, const std::string& clipboardId, const std::string& requestId,
                          const std::string& filePath, const FileDescriptor& descriptor) {
    if (descriptor.fileSize > kMaxClipboardFileSize || filePath.empty() || filePath.size() > 4096 ||
        filePath.find('\0') != std::string::npos || descriptor.fileName.empty() || descriptor.fileName.size() > 4096)
        return {};
    Bytes entryBody = makeDirectoryEntryBody(descriptor);
    tutil::NetworkBuffer payload(tutil::Serializer::Size(hostName) + tutil::Serializer::Size(clipboardId) +
                                 tutil::Serializer::Size(requestId) + tutil::Serializer::Size(filePath) +
                                 entryBody.size() + sizeof(tutil::ui64) + sizeof(tutil::ui32));
    payload << hostName << clipboardId << requestId << filePath;
    payload.Write(entryBody.data(), entryBody.size());
    // u64 BE offset (0 = start from beginning) + u32 BE totalSize (file size).
    // The Windows peer expects these fields; omitting them causes the
    // connection to close.
    payload << static_cast<tutil::ui64>(0) << static_cast<tutil::ui32>(descriptor.fileSize);
    return makeFarsPacket("GetFileDataPacket", 1, bytesFromBuffer(payload));
}

Bytes makeFileDataBody(const std::string& hostName, const std::string& clipboardId, const std::string& requestId,
                       const std::string& filePath, const FileDescriptor& descriptor, const Bytes& data,
                       std::uint64_t offset) {
    if (data.size() > kMaxClipboardFileSize || data.size() > std::numeric_limits<tutil::ui32>::max() ||
        offset > descriptor.fileSize || data.size() > descriptor.fileSize - offset ||
        descriptor.fileSize > kMaxClipboardFileSize || filePath.empty() || filePath.size() > 4096 ||
        filePath.find('\0') != std::string::npos || descriptor.fileName.empty() || descriptor.fileName.size() > 4096)
        return {};
    // Compress the file data with zlib
    Bytes compressed = deflateClipboardPayload(data);
    if (compressed.empty())
        compressed = data;  // fall back to raw if compression fails

    Bytes entryBody = makeDirectoryEntryBody(descriptor);
    const std::size_t dataSize = compressed.size();
    tutil::NetworkBuffer payload(tutil::Serializer::Size(hostName) + tutil::Serializer::Size(clipboardId) +
                                 tutil::Serializer::Size(requestId) + tutil::Serializer::Size(filePath) +
                                 entryBody.size() + sizeof(tutil::ui64) + sizeof(tutil::ui32) + sizeof(tutil::ui8) +
                                 tutil::SizeT(dataSize).Size() + sizeof(tutil::ui8) + tutil::SizeT(dataSize).Size() +
                                 tutil::SizeT(kDefaultAllocator.size()).Size() + kDefaultAllocator.size() + dataSize);
    payload << hostName << clipboardId << requestId << filePath;
    payload.Write(entryBody.data(), entryBody.size());
    // u64 BE offset (0 for single-chunk) + u32 BE totalSize
    payload << static_cast<tutil::ui64>(offset) << static_cast<tutil::ui32>(descriptor.fileSize);
    // DefaultAllocator wrapper
    payload << static_cast<tutil::ui8>(0x02) << tutil::SizeT(dataSize) << static_cast<tutil::ui8>(0x01)
            << tutil::SizeT(dataSize) << tutil::SizeT(kDefaultAllocator.size());
    payload.Write(kDefaultAllocator.data(), kDefaultAllocator.size());
    if (!compressed.empty())
        payload.Write(compressed.data(), compressed.size());
    return makeFarsPacket("FileDataPacket", 1, bytesFromBuffer(payload));
}

Bytes makeFileDescriptorsFrame(const std::string& hostName, const std::string& clipboardId,
                               const std::string& requestId, const std::vector<FileDescriptor>& descriptors,
                               const Bytes& sessionKeyId, const Bytes& sessionKey, std::string* error) {
    const Bytes body = makeFileDescriptorsBody(hostName, clipboardId, requestId, descriptors);
    if (body.empty()) {
        setFlowProtocolError(error, "invalid FileDescriptors metadata or transfer exceeds limit");
        return {};
    }
    const Bytes plaintext = makeGlobalClipboardPlaintext(hostName, body, kClipboardGlobalPad, error);
    if (plaintext.empty())
        return {};
    return buildMarconiFrame(sessionKeyId, sessionKey, plaintext, error);
}

Bytes makeGetFileDescriptorsFrame(const std::string& hostName, const std::string& clipboardId,
                                  const std::string& requestId, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                  std::string* error) {
    const Bytes plaintext = makeGlobalClipboardPlaintext(
        hostName, makeGetFileDescriptorsBody(hostName, clipboardId, requestId), kClipboardGlobalPad, error);
    if (plaintext.empty())
        return {};
    return buildMarconiFrame(sessionKeyId, sessionKey, plaintext, error);
}

Bytes makeGetFileDataFrame(const std::string& hostName, const std::string& clipboardId, const std::string& requestId,
                           const std::string& filePath, const FileDescriptor& descriptor, const Bytes& sessionKeyId,
                           const Bytes& sessionKey, std::string* error) {
    const Bytes body = makeGetFileDataBody(hostName, clipboardId, requestId, filePath, descriptor);
    if (body.empty()) {
        setFlowProtocolError(error, "invalid GetFileData path or file size");
        return {};
    }
    const Bytes plaintext = makeGlobalClipboardPlaintext(hostName, body, kClipboardGlobalPad, error);
    if (plaintext.empty())
        return {};
    return buildMarconiFrame(sessionKeyId, sessionKey, plaintext, error);
}

Bytes makeFileDataFrame(const std::string& hostName, const std::string& clipboardId, const std::string& requestId,
                        const std::string& filePath, const FileDescriptor& descriptor, const Bytes& data,
                        const Bytes& sessionKeyId, const Bytes& sessionKey, std::string* error,
                        std::uint64_t offset) {
    const Bytes body = makeFileDataBody(hostName, clipboardId, requestId, filePath, descriptor, data, offset);
    if (body.empty()) {
        setFlowProtocolError(error, "invalid FileData metadata or data exceeds limit");
        return {};
    }
    const Bytes plaintext = makeGlobalClipboardPlaintext(hostName, body, kClipboardGlobalPad, error);
    if (plaintext.empty())
        return {};
    return buildMarconiFrame(sessionKeyId, sessionKey, plaintext, error);
}

}  // namespace logi::flow::lib
