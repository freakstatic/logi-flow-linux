#include "logi/flow/lib/protocol/ClipboardInflate.hpp"
#include "logi/flow/lib/protocol/FlowProtocolInternal.hpp"

#include <algorithm>
#include <bit>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace logi::flow::lib {
namespace {

// Native schemas and addresses: developer-notes/clipboard-protocol-audit.md sections 2–5.
// Do not deserialize upstream strings, SerializableHeader or allocator objects
// directly: their peer-declared lengths can allocate before bounds validation.
constexpr std::size_t kMaxString = 4096;
constexpr std::size_t kMaxMessage = std::size_t{64} * 1024;
constexpr std::size_t kMaxTraceback = 64;
constexpr std::size_t kMaxBuffer = kMaxClipboardTextSize + (std::size_t{1024} * 1024);

void check(bool valid, const char* message) {
    if (!valid)
        throw std::runtime_error(message);
}

struct Reader {
    std::string_view bytes;
    std::size_t pos = 0;

    std::string_view take(std::uint64_t n) {
        check(n <= bytes.size() - pos, "clipboard field truncated");
        auto value = bytes.substr(pos, static_cast<std::size_t>(n));
        pos += static_cast<std::size_t>(n);
        return value;
    }
    std::uint8_t byte() { return static_cast<unsigned char>(take(1)[0]); }
    std::uint64_t integer(unsigned width) {
        std::uint64_t value = 0;
        for (unsigned i = 0; i < width; ++i)
            value = (value << 8) | byte();
        return value;
    }
    std::uint64_t size() {
        const auto first = byte();
        if (first == 0)
            return integer(8);
        unsigned width = 1;
        while ((first & (1u << (width - 1))) == 0)
            ++width;
        std::uint64_t value = first;
        for (unsigned i = 1; i < width; ++i)
            value |= static_cast<std::uint64_t>(byte()) << (i * 8);
        return value >> width;
    }
    std::string string(std::size_t limit = kMaxString) {
        const auto n = size();
        check(n <= limit, "clipboard string exceeds limit");
        return std::string(take(n));
    }
    bool boolean() {
        const auto value = byte();
        check(value <= 1, "clipboard bool invalid");
        return value != 0;
    }
    void end() const { check(pos == bytes.size(), "clipboard trailing payload bytes"); }
};

struct Writer {
    Bytes bytes;
    void byte(std::uint8_t value) { bytes.push_back(static_cast<char>(value)); }
    void integer(std::uint64_t value, unsigned width) {
        for (unsigned i = width; i > 0; --i)
            byte(static_cast<std::uint8_t>(value >> ((i - 1) * 8)));
    }
    void size(std::uint64_t value) { bytes += encodeSizeT(value); }
    void string(const std::string& value, std::size_t limit = kMaxString) {
        check(value.size() <= limit, "clipboard string exceeds limit");
        size(value.size());
        bytes += value;
    }
};

template <class T> void readCommon(Reader& reader, T& parsed) {
    parsed.hostName = reader.string();
    parsed.clipboardId = reader.string();
    parsed.requestId = reader.string();
}

void writeCommon(Writer& writer, const std::string& host, const std::string& clipboard,
                 const std::string& request) {
    writer.string(host);
    writer.string(clipboard);
    writer.string(request);
}

template <class T, class F> core::Result<T> parseChecked(const Bytes& payload, F parse) {
    try {
        check(payload.size() <= kMaxBuffer + (std::size_t{1024} * 1024), "clipboard packet exceeds limit");
        Reader reader{payload};
        T parsed;
        parse(reader, parsed);
        reader.end();
        return parsed;
    } catch (const std::exception& ex) {
        return core::Error(core::ErrorCode::Protocol, ex.what());
    } catch (...) {
        return core::Error(core::ErrorCode::Protocol, "clipboard parse failed");
    }
}

template <class F> Bytes build(const char* name, F write) {
    try {
        Writer writer;
        write(writer);
        return makeFarsPacket(name, 1, writer.bytes);
    } catch (...) {
        return {};
    }
}

void validPath(const std::string& path) {
    check(!path.empty() && path.size() <= kMaxString && path.find('\0') == std::string::npos,
          "clipboard path invalid");
}

void validDescriptor(const FileDescriptor& desc) {
    validPath(desc.fileName);
    check(desc.fileSystem <= FileDescriptor::POSIX && desc.entryType <= FileDescriptor::Link,
          "clipboard Directory::Entry enum invalid");
}

FileDescriptor readEntry(Reader& reader) {
    check(reader.take(4) == "FARS", "Directory::Entry FARS missing");
    check(reader.string(64) == "Directory::Entry", "Directory::Entry type invalid");
    check(reader.integer(2) == 1, "Directory::Entry version invalid");
    const auto length = reader.size();
    check(length <= kMaxString + 64, "Directory::Entry size exceeds limit");
    Reader entry{reader.take(length)};
    FileDescriptor desc;
    desc.fileSystem = entry.byte();
    desc.entryType = entry.byte();
    desc.fileName = entry.string();
    validDescriptor(desc);
    const auto metadata = static_cast<std::uint32_t>(entry.integer(4));
    if (desc.fileSystem == FileDescriptor::Windows)
        desc.attributes = metadata;
    else
        desc.mode = std::bit_cast<std::int32_t>(metadata);
    desc.creationTime = std::bit_cast<std::int64_t>(entry.integer(8));
    desc.lastAccessTime = std::bit_cast<std::int64_t>(entry.integer(8));
    desc.lastWriteTime = std::bit_cast<std::int64_t>(entry.integer(8));
    desc.fileSize = entry.size();
    entry.end();
    return desc;
}

void writeEntry(Writer& writer, const FileDescriptor& desc) {
    validDescriptor(desc);
    Writer entry;
    entry.byte(desc.fileSystem);
    entry.byte(desc.entryType);
    entry.string(desc.fileName);
    entry.integer(desc.fileSystem == FileDescriptor::Windows ? desc.attributes :
                  std::bit_cast<std::uint32_t>(desc.mode), 4);
    entry.integer(static_cast<std::uint64_t>(desc.creationTime), 8);
    entry.integer(static_cast<std::uint64_t>(desc.lastAccessTime), 8);
    entry.integer(static_cast<std::uint64_t>(desc.lastWriteTime), 8);
    entry.size(desc.fileSize);
    writer.bytes += makeFarsPacket("Directory::Entry", 1, entry.bytes);
}

Bytes readBuffer(Reader& reader, std::size_t maxOutput, std::uint8_t& endian) {
    endian = reader.byte();
    check(endian <= 2, "clipboard Buffer endian invalid");
    const auto length = reader.size();
    const auto readOffset = reader.size();
    const auto writeOffset = reader.size();
    check(length <= kMaxBuffer && readOffset <= writeOffset && writeOffset <= length,
          "clipboard Buffer bounds invalid");
    const auto allocator = reader.string(128);
    // Metadata only. Never invoke a peer-selected allocator constructor.
    check(allocator == "DefaultAllocator" || allocator == "thekogans::util::DefaultAllocator",
          "clipboard Buffer allocator unsupported");
    const auto backing = reader.take(length);
    const auto used = backing.substr(static_cast<std::size_t>(readOffset),
                                     static_cast<std::size_t>(writeOffset - readOffset));
    // Native Buffer::Inflate has an explicit empty-used-region no-data path.
    if (used.empty())
        return {};
    auto inflated = inflateClipboardPayloadChecked(Bytes(used), maxOutput);
    if (!inflated.has_value())
        throw std::runtime_error("clipboard zlib stream invalid or exceeds limit");
    return std::move(*inflated);
}

void writeBuffer(Writer& writer, const Bytes& data) {
    check(data.size() <= kMaxClipboardTextSize, "clipboard data exceeds limit");
    const auto compressed = deflateClipboardPayload(data);
    check(!compressed.empty() && compressed.size() <= kMaxBuffer, "clipboard compression failed");
    writer.byte(2);
    writer.size(compressed.size());
    writer.size(0);
    writer.size(compressed.size());
    writer.string("DefaultAllocator");
    writer.bytes += compressed;
}

template <class T> void readRange(Reader& reader, T& parsed) {
    readCommon(reader, parsed);
    parsed.filePath = reader.string();
    validPath(parsed.filePath);
    parsed.descriptor = readEntry(reader);
    parsed.descriptor.filePath = parsed.filePath;
    parsed.offset = reader.integer(8);
    parsed.requestedCount = static_cast<std::uint32_t>(reader.integer(4));
    check(parsed.offset <= parsed.descriptor.fileSize, "clipboard range offset beyond EOF");
}

void writeRange(Writer& writer, const std::string& host, const std::string& clipboard,
                const std::string& request, const std::string& path, const FileDescriptor& descriptor,
                std::uint64_t offset, std::uint32_t count) {
    validPath(path);
    check(offset <= descriptor.fileSize, "clipboard range offset beyond EOF");
    writeCommon(writer, host, clipboard, request);
    writer.string(path);
    writeEntry(writer, descriptor);
    writer.integer(offset, 8);
    writer.integer(count, 4);
}

Bytes clipboardFrame(const std::string& host, const Bytes& body, const Bytes& keyId,
                     const Bytes& key, std::string* error) {
    if (body.empty()) {
        setFlowProtocolError(error, "invalid clipboard packet metadata, range or compression");
        return {};
    }
    auto frames = makeGlobalDataFrames(host, body, keyId, key, error);
    if (frames.empty())
        return {};
    std::size_t wireBytes = 0;
    for (const auto& frame : frames) {
        if (frame.size() > std::numeric_limits<std::size_t>::max() - wireBytes) {
            setFlowProtocolError(error, "GlobalData frame bundle length overflow");
            return {};
        }
        wireBytes += frame.size();
    }
    Bytes bundle;
    bundle.reserve(wireBytes);
    for (auto& frame : frames)
        bundle.append(frame);
    return bundle;
}

}  // namespace

ClipboardPacketKind classifyClipboardPacket(const std::string& name) {
    if (name == "ClipboardUpdatePacket") return ClipboardPacketKind::Update;
    if (name == "FormatDataPacket") return ClipboardPacketKind::FormatData;
    if (name == "GetFormatDataPacket") return ClipboardPacketKind::GetFormatData;
    if (name == "ErrorPacket") return ClipboardPacketKind::Error;
    if (name == "FileDescriptorsPacket") return ClipboardPacketKind::FileDescriptors;
    if (name == "FileDataPacket") return ClipboardPacketKind::FileData;
    if (name == "GetFileDataPacket") return ClipboardPacketKind::GetFileData;
    if (name == "GetFileDescriptorsPacket") return ClipboardPacketKind::GetFileDescriptors;
    if (name == "GetFolderFileDescriptorsPacket") return ClipboardPacketKind::GetFolderFileDescriptors;
    return ClipboardPacketKind::Unknown;
}

bool isClipboardPacket(const std::string& name) {
    return classifyClipboardPacket(name) != ClipboardPacketKind::Unknown;
}

core::Result<ClipboardUpdatePayload> parseClipboardUpdatePayloadResult(const Bytes& payload) {
    return parseChecked<ClipboardUpdatePayload>(payload, [](Reader& reader, auto& parsed) {
        parsed.hostName = reader.string();
        parsed.clipboardId = reader.string();
        const auto count = reader.size();
        check(count <= 64 && count <= reader.bytes.size() - reader.pos, "clipboard format count exceeds limit");
        for (std::uint64_t i = 0; i < count; ++i)
            parsed.formats.push_back(reader.string());
    });
}

bool parseClipboardUpdatePayload(const Bytes& payload, ClipboardUpdatePayload* parsed) {
    auto result = parseClipboardUpdatePayloadResult(payload);
    if (!result) return false;
    if (parsed) *parsed = std::move(result.value());
    return true;
}

bool parseClipboardUpdatePayload(const Bytes& payload, std::string* host, std::string* clipboard,
                                 std::vector<std::string>* formats) {
    ClipboardUpdatePayload parsed;
    if (!parseClipboardUpdatePayload(payload, &parsed)) return false;
    if (host) *host = std::move(parsed.hostName);
    if (clipboard) *clipboard = std::move(parsed.clipboardId);
    if (formats) *formats = std::move(parsed.formats);
    return true;
}

bool parseGetFormatDataPayload(const Bytes& payload, GetFormatDataPayload* parsed) {
    auto result = parseChecked<GetFormatDataPayload>(payload, [](Reader& reader, auto& value) {
        readCommon(reader, value);
        value.formatName = reader.string();
    });
    if (!result) return false;
    if (parsed) *parsed = std::move(result.value());
    return true;
}

bool parseGetFormatDataPayload(const Bytes& payload, std::string* host, std::string* clipboard,
                               std::string* request, std::string* format) {
    GetFormatDataPayload parsed;
    if (!parseGetFormatDataPayload(payload, &parsed)) return false;
    if (host) *host = std::move(parsed.hostName);
    if (clipboard) *clipboard = std::move(parsed.clipboardId);
    if (request) *request = std::move(parsed.requestId);
    if (format) *format = std::move(parsed.formatName);
    return true;
}

core::Result<FormatDataPayload> parseFormatDataPayloadResult(const Bytes& payload) {
    return parseChecked<FormatDataPayload>(payload, [](Reader& reader, auto& parsed) {
        readCommon(reader, parsed);
        parsed.formatName = reader.string();
        parsed.data = readBuffer(reader, kMaxClipboardTextSize, parsed.dataEndianness);
    });
}

bool parseFormatDataPayload(const Bytes& payload, FormatDataPayload* parsed) {
    auto result = parseFormatDataPayloadResult(payload);
    if (!result) return false;
    if (parsed) *parsed = std::move(result.value());
    return true;
}

bool parseFormatDataPayload(const Bytes& payload, std::string* host, std::string* clipboard,
                            std::string* request, std::string* format, Bytes* data) {
    FormatDataPayload parsed;
    if (!parseFormatDataPayload(payload, &parsed)) return false;
    if (host) *host = std::move(parsed.hostName);
    if (clipboard) *clipboard = std::move(parsed.clipboardId);
    if (request) *request = std::move(parsed.requestId);
    if (format) *format = std::move(parsed.formatName);
    if (data) *data = std::move(parsed.data);
    return true;
}

core::Result<FileDescriptorsPayload> parseFileDescriptorsPayloadResult(const Bytes& payload) {
    return parseChecked<FileDescriptorsPayload>(payload, [](Reader& reader, auto& parsed) {
        readCommon(reader, parsed);
        const auto count = reader.size();
        check(count <= kMaxClipboardFileCount && count <= reader.bytes.size() - reader.pos,
              "clipboard descriptor count exceeds limit");
        for (std::uint64_t i = 0; i < count; ++i) {
            auto path = reader.string();
            validPath(path);
            auto desc = readEntry(reader);
            desc.filePath = std::move(path);
            parsed.descriptors.push_back(std::move(desc));
        }
        const auto os = reader.byte();
        check(os <= 3, "clipboard sender OS invalid");
        parsed.senderOS = static_cast<ClipboardSenderOS>(os);
    });
}

core::Result<GetFileDescriptorsPayload> parseGetFileDescriptorsPayloadResult(const Bytes& payload) {
    return parseChecked<GetFileDescriptorsPayload>(payload, [](Reader& reader, auto& parsed) {
        readCommon(reader, parsed);
        parsed.topLevelOnly = reader.boolean();
    });
}

core::Result<GetFolderFileDescriptorsPayload> parseGetFolderFileDescriptorsPayloadResult(const Bytes& payload) {
    return parseChecked<GetFolderFileDescriptorsPayload>(payload, [](Reader& reader, auto& parsed) {
        readCommon(reader, parsed);
        parsed.folderPath = reader.string();
        validPath(parsed.folderPath);
        parsed.topLevelOnly = reader.boolean();
    });
}

core::Result<GetFileDataPayload> parseGetFileDataPayloadResult(const Bytes& payload) {
    return parseChecked<GetFileDataPayload>(payload, [](Reader& reader, auto& parsed) { readRange(reader, parsed); });
}

core::Result<FileDataPayload> parseFileDataPayloadResult(const Bytes& payload) {
    return parseChecked<FileDataPayload>(payload, [](Reader& reader, auto& parsed) {
        readRange(reader, parsed);
        const auto maximum = std::min<std::uint64_t>({parsed.requestedCount,
            parsed.descriptor.fileSize - parsed.offset, kMaxClipboardFileSize});
        parsed.data = readBuffer(reader, static_cast<std::size_t>(maximum), parsed.dataEndianness);
    });
}

core::Result<ErrorPayload> parseErrorPayloadResult(const Bytes& payload) {
    return parseChecked<ErrorPayload>(payload, [](Reader& reader, auto& parsed) {
        readCommon(reader, parsed);
        parsed.errorCode = static_cast<std::uint32_t>(reader.integer(4));
        parsed.message = reader.string(kMaxMessage);
        const auto count = reader.size();
        check(count <= kMaxTraceback && count <= (reader.bytes.size() - reader.pos) / 7,
              "clipboard traceback count exceeds limit");
        for (std::uint64_t i = 0; i < count; ++i) {
            ClipboardTracebackLocation location;
            location.sourceFile = reader.string();
            location.function = reader.string();
            location.line = static_cast<std::uint32_t>(reader.integer(4));
            location.buildTime = reader.string();
            parsed.traceback.push_back(std::move(location));
        }
    });
}

Bytes makeClipboardUpdateBody(const std::string& host, const std::string& clipboard,
                              const std::vector<std::string>& formats) {
    return build("ClipboardUpdatePacket", [&](Writer& writer) {
        check(formats.size() <= 64, "clipboard format count exceeds limit");
        writer.string(host);
        writer.string(clipboard);
        writer.size(formats.size());
        for (const auto& format : formats) writer.string(format);
    });
}

Bytes makeGetFormatDataBody(const std::string& host, const std::string& clipboard,
                            const std::string& request, const std::string& format) {
    return build("GetFormatDataPacket", [&](Writer& writer) {
        writeCommon(writer, host, clipboard, request);
        writer.string(format);
    });
}

Bytes makeFormatDataBody(const std::string& host, const std::string& clipboard, const std::string& request,
                         const std::string& format, const Bytes& data) {
    return build("FormatDataPacket", [&](Writer& writer) {
        writeCommon(writer, host, clipboard, request);
        writer.string(format);
        writeBuffer(writer, data);
    });
}

Bytes makeFileDescriptorsBody(const std::string& host, const std::string& clipboard, const std::string& request,
                              const std::vector<FileDescriptor>& descriptors, ClipboardSenderOS senderOS) {
    return build("FileDescriptorsPacket", [&](Writer& writer) {
        check(descriptors.size() <= kMaxClipboardFileCount && static_cast<unsigned>(senderOS) <= 3,
              "clipboard descriptors or OS invalid");
        writeCommon(writer, host, clipboard, request);
        writer.size(descriptors.size());
        for (const auto& desc : descriptors) {
            const auto& path = desc.filePath.empty() ? desc.fileName : desc.filePath;
            validPath(path);
            writer.string(path);
            writeEntry(writer, desc);
        }
        writer.byte(static_cast<std::uint8_t>(senderOS));
    });
}

Bytes makeGetFileDescriptorsBody(const std::string& host, const std::string& clipboard,
                                 const std::string& request, bool topLevelOnly) {
    return build("GetFileDescriptorsPacket", [&](Writer& writer) {
        writeCommon(writer, host, clipboard, request);
        writer.byte(topLevelOnly);
    });
}

Bytes makeGetFolderFileDescriptorsBody(const std::string& host, const std::string& clipboard,
                                       const std::string& request, const std::string& path, bool topLevelOnly) {
    return build("GetFolderFileDescriptorsPacket", [&](Writer& writer) {
        validPath(path);
        writeCommon(writer, host, clipboard, request);
        writer.string(path);
        writer.byte(topLevelOnly);
    });
}

Bytes makeErrorBody(const ErrorPayload& error) {
    return build("ErrorPacket", [&](Writer& writer) {
        writeCommon(writer, error.hostName, error.clipboardId, error.requestId);
        writer.integer(error.errorCode, 4);
        writer.string(error.message, kMaxMessage);
        check(error.traceback.size() <= kMaxTraceback, "clipboard traceback count exceeds limit");
        writer.size(error.traceback.size());
        for (const auto& location : error.traceback) {
            writer.string(location.sourceFile);
            writer.string(location.function);
            writer.integer(location.line, 4);
            writer.string(location.buildTime);
        }
    });
}

Bytes makeGetFileDataBody(const std::string& host, const std::string& clipboard, const std::string& request,
                          const std::string& path, const FileDescriptor& descriptor, std::uint64_t offset) {
    if (offset > descriptor.fileSize)
        return {};
    return makeGetFileDataBody(host, clipboard, request, path, descriptor, offset,
        static_cast<std::uint32_t>(std::min<std::uint64_t>(descriptor.fileSize - offset,
                                                        kDefaultClipboardRequestedCount)));
}

Bytes makeGetFileDataBody(const std::string& host, const std::string& clipboard, const std::string& request,
                          const std::string& path, const FileDescriptor& descriptor, std::uint64_t offset,
                          std::uint32_t requestedCount) {
    return build("GetFileDataPacket", [&](Writer& writer) {
        writeRange(writer, host, clipboard, request, path, descriptor, offset, requestedCount);
    });
}

Bytes makeFileDataBody(const std::string& host, const std::string& clipboard, const std::string& request,
                       const std::string& path, const FileDescriptor& descriptor, const Bytes& data,
                       std::uint64_t offset) {
    if (data.size() > std::numeric_limits<std::uint32_t>::max()) return {};
    return makeFileDataBody(host, clipboard, request, path, descriptor, data, offset,
                            static_cast<std::uint32_t>(data.size()));
}

Bytes makeFileDataBody(const std::string& host, const std::string& clipboard, const std::string& request,
                       const std::string& path, const FileDescriptor& descriptor, const Bytes& data,
                       std::uint64_t offset, std::uint32_t requestedCount) {
    return build("FileDataPacket", [&](Writer& writer) {
        writeRange(writer, host, clipboard, request, path, descriptor, offset, requestedCount);
        check(data.size() <= requestedCount && data.size() <= descriptor.fileSize - offset,
              "clipboard data exceeds range");
        writeBuffer(writer, data);
    });
}

Bytes makeClipboardUpdateFrame(const std::string& host, const std::string& clipboard,
                               const std::vector<std::string>& formats, const Bytes& keyId,
                               const Bytes& key, std::string* error) {
    return clipboardFrame(host, makeClipboardUpdateBody(host, clipboard, formats), keyId, key, error);
}

Bytes makeGetFormatDataFrame(const std::string& host, const std::string& clipboard, const std::string& request,
                             const std::string& format, const Bytes& keyId, const Bytes& key, std::string* error) {
    return clipboardFrame(host, makeGetFormatDataBody(host, clipboard, request, format), keyId, key, error);
}

Bytes makeFormatDataFrame(const std::string& host, const std::string& clipboard, const std::string& request,
                          const std::string& format, const Bytes& data, const Bytes& keyId,
                          const Bytes& key, std::string* error) {
    return clipboardFrame(host, makeFormatDataBody(host, clipboard, request, format, data), keyId, key, error);
}

Bytes makeFileDescriptorsFrame(const std::string& host, const std::string& clipboard, const std::string& request,
                               const std::vector<FileDescriptor>& descriptors, const Bytes& keyId,
                               const Bytes& key, std::string* error) {
    return clipboardFrame(host, makeFileDescriptorsBody(host, clipboard, request, descriptors), keyId, key, error);
}

Bytes makeGetFileDescriptorsFrame(const std::string& host, const std::string& clipboard,
                                  const std::string& request, const Bytes& keyId, const Bytes& key,
                                  std::string* error) {
    return clipboardFrame(host, makeGetFileDescriptorsBody(host, clipboard, request), keyId, key, error);
}

Bytes makeGetFileDataFrame(const std::string& host, const std::string& clipboard, const std::string& request,
                           const std::string& path, const FileDescriptor& descriptor, const Bytes& keyId,
                           const Bytes& key, std::string* error) {
    return clipboardFrame(host, makeGetFileDataBody(host, clipboard, request, path, descriptor), keyId, key, error);
}

Bytes makeGetFileDataFrame(const std::string& host, const std::string& clipboard, const std::string& request,
                           const std::string& path, const FileDescriptor& descriptor, std::uint64_t offset,
                           std::uint32_t requestedCount, const Bytes& keyId, const Bytes& key, std::string* error) {
    return clipboardFrame(host, makeGetFileDataBody(host, clipboard, request, path, descriptor, offset,
                           requestedCount), keyId, key, error);
}

Bytes makeFileDataFrame(const std::string& host, const std::string& clipboard, const std::string& request,
                        const std::string& path, const FileDescriptor& descriptor, const Bytes& data,
                        const Bytes& keyId, const Bytes& key, std::string* error, std::uint64_t offset) {
    return clipboardFrame(host, makeFileDataBody(host, clipboard, request, path, descriptor, data, offset),
                           keyId, key, error);
}

Bytes makeFileDataFrame(const std::string& host, const std::string& clipboard, const std::string& request,
                        const std::string& path, const FileDescriptor& descriptor, const Bytes& data,
                        std::uint64_t offset, std::uint32_t requestedCount, const Bytes& keyId,
                        const Bytes& key, std::string* error) {
    return clipboardFrame(host, makeFileDataBody(host, clipboard, request, path, descriptor, data, offset,
                           requestedCount), keyId, key, error);
}

}  // namespace logi::flow::lib
