#include "logi/flow/lib/protocol/ClipboardInflate.hpp"
#include "logi/flow/lib/protocol/FlowProtocolInternal.hpp"
#include "logi/flow/lib/protocol/WireReader.hpp"

#include <algorithm>
#include <bit>
#include <limits>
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

struct Writer {
    Bytes bytes;
    bool failed = false;

    void check(bool valid) {
        if (!valid)
            failed = true;
    }
    void byte(std::uint8_t value) {
        if (!failed)
            bytes.push_back(static_cast<char>(value));
    }
    void integer(std::uint64_t value, unsigned width) {
        for (unsigned i = width; i > 0; --i)
            byte(static_cast<std::uint8_t>(value >> ((i - 1) * 8)));
    }
    void size(std::uint64_t value) {
        if (!failed)
            bytes += encodeSizeT(value);
    }
    void string(const std::string& value, std::size_t limit = kMaxString) {
        check(value.size() <= limit);
        if (!failed) {
            size(value.size());
            bytes += value;
        }
    }
};

std::string readBoundedStr(WireCursor& reader, std::size_t limit = kMaxString) {
    return reader.string(limit, "clipboard string exceeds limit", "clipboard field truncated");
}

template <class T>
void readCommon(WireCursor& reader, T& parsed) {
    parsed.hostName = readBoundedStr(reader);
    parsed.clipboardId = readBoundedStr(reader);
    parsed.requestId = readBoundedStr(reader);
}

void writeCommon(Writer& writer, const std::string& host, const std::string& clipboard, const std::string& request) {
    writer.string(host);
    writer.string(clipboard);
    writer.string(request);
}

template <class T, class F>
core::Result<T> parseChecked(const Bytes& payload, F parse) {
    if (payload.size() > kMaxBuffer + (std::size_t{1024} * 1024))
        return core::Error(core::ErrorCode::Protocol, "clipboard packet exceeds limit");
    WireCursor reader(payload);
    T parsed;
    parse(reader, parsed);
    reader.requireEnd("clipboard trailing payload bytes");
    return reader.finish(std::move(parsed));
}

template <class F>
Bytes build(const char* name, F write) {
    Writer writer;
    write(writer);
    if (writer.failed)
        return {};
    return makeFarsPacket(name, 1, writer.bytes);
}

bool isValidPath(std::string_view path) noexcept {
    return !path.empty() && path.size() <= kMaxString && path.find('\0') == std::string_view::npos;
}

bool isValidDescriptor(const FileDescriptor& desc) noexcept {
    return isValidPath(desc.fileName) && desc.fileSystem <= FileDescriptor::POSIX &&
           desc.entryType <= FileDescriptor::Link;
}

FileDescriptor readEntry(WireCursor& reader) {
    reader.check(reader.take(4, "clipboard field truncated") == "FARS", "Directory::Entry FARS missing");
    reader.check(readBoundedStr(reader, 64) == "Directory::Entry", "Directory::Entry type invalid");
    reader.check(reader.be(2, "clipboard field truncated") == 1, "Directory::Entry version invalid");
    const auto length = reader.sizeT("clipboard field truncated");
    reader.check(length <= kMaxString + 64, "Directory::Entry size exceeds limit");
    const auto rawEntry = reader.take(length, "clipboard field truncated");
    if (!reader.ok())
        return {};
    WireCursor entry(rawEntry);
    FileDescriptor desc;
    desc.fileSystem = entry.byte("clipboard field truncated");
    desc.entryType = entry.byte("clipboard field truncated");
    desc.fileName = readBoundedStr(entry);
    entry.check(isValidDescriptor(desc), "clipboard Directory::Entry enum invalid");
    const auto metadata = static_cast<std::uint32_t>(entry.be(4, "clipboard field truncated"));
    if (desc.fileSystem == FileDescriptor::Windows)
        desc.attributes = metadata;
    else
        desc.mode = std::bit_cast<std::int32_t>(metadata);
    desc.creationTime = std::bit_cast<std::int64_t>(entry.be(8, "clipboard field truncated"));
    desc.lastAccessTime = std::bit_cast<std::int64_t>(entry.be(8, "clipboard field truncated"));
    desc.lastWriteTime = std::bit_cast<std::int64_t>(entry.be(8, "clipboard field truncated"));
    desc.fileSize = entry.sizeT("clipboard field truncated");
    entry.requireEnd("clipboard trailing payload bytes");
    if (const auto& err = entry.error())
        reader.fail(err->message(), err->code());
    return desc;
}

void writeEntry(Writer& writer, const FileDescriptor& desc) {
    writer.check(isValidDescriptor(desc));
    if (writer.failed)
        return;
    Writer entry;
    entry.byte(desc.fileSystem);
    entry.byte(desc.entryType);
    entry.string(desc.fileName);
    entry.integer(
        desc.fileSystem == FileDescriptor::Windows ? desc.attributes : std::bit_cast<std::uint32_t>(desc.mode), 4);
    entry.integer(static_cast<std::uint64_t>(desc.creationTime), 8);
    entry.integer(static_cast<std::uint64_t>(desc.lastAccessTime), 8);
    entry.integer(static_cast<std::uint64_t>(desc.lastWriteTime), 8);
    entry.size(desc.fileSize);
    if (entry.failed) {
        writer.failed = true;
        return;
    }
    writer.bytes += makeFarsPacket("Directory::Entry", 1, entry.bytes);
}

Bytes readBuffer(WireCursor& reader, std::size_t maxOutput, std::uint8_t& endian) {
    endian = reader.byte("clipboard field truncated");
    reader.check(endian <= 2, "clipboard Buffer endian invalid");
    const auto length = reader.sizeT("clipboard field truncated");
    const auto readOffset = reader.sizeT("clipboard field truncated");
    const auto writeOffset = reader.sizeT("clipboard field truncated");
    reader.check(length <= kMaxBuffer && readOffset <= writeOffset && writeOffset <= length,
                 "clipboard Buffer bounds invalid");
    const auto allocator = readBoundedStr(reader, 128);
    // Metadata only. Never invoke a peer-selected allocator constructor.
    reader.check(allocator == "DefaultAllocator" || allocator == "thekogans::util::DefaultAllocator",
                 "clipboard Buffer allocator unsupported");
    const auto backing = reader.take(length, "clipboard field truncated");
    if (!reader.ok())
        return {};
    const auto used =
        backing.substr(static_cast<std::size_t>(readOffset), static_cast<std::size_t>(writeOffset - readOffset));
    // Native Buffer::Inflate has an explicit empty-used-region no-data path.
    if (used.empty())
        return {};
    auto inflated = inflateClipboardPayloadChecked(Bytes(used), maxOutput);
    if (!inflated.has_value()) {
        reader.fail("clipboard zlib stream invalid or exceeds limit");
        return {};
    }
    return std::move(*inflated);
}

void writeBuffer(Writer& writer, const Bytes& data) {
    writer.check(data.size() <= kMaxClipboardTextSize);
    if (writer.failed)
        return;
    const auto compressed = deflateClipboardPayload(data);
    writer.check(!compressed.empty() && compressed.size() <= kMaxBuffer);
    if (writer.failed)
        return;
    writer.byte(2);
    writer.size(compressed.size());
    writer.size(0);
    writer.size(compressed.size());
    writer.string("DefaultAllocator");
    if (!writer.failed)
        writer.bytes += compressed;
}

template <class T>
void readRange(WireCursor& reader, T& parsed) {
    readCommon(reader, parsed);
    parsed.filePath = readBoundedStr(reader);
    reader.check(isValidPath(parsed.filePath), "clipboard path invalid");
    parsed.descriptor = readEntry(reader);
    parsed.descriptor.filePath = parsed.filePath;
    parsed.offset = reader.be(8, "clipboard field truncated");
    parsed.requestedCount = static_cast<std::uint32_t>(reader.be(4, "clipboard field truncated"));
    reader.check(parsed.offset <= parsed.descriptor.fileSize, "clipboard range offset beyond EOF");
}

void writeRange(Writer& writer, const std::string& host, const std::string& clipboard, const std::string& request,
                const std::string& path, const FileDescriptor& descriptor, std::uint64_t offset, std::uint32_t count) {
    writer.check(isValidPath(path));
    writer.check(offset <= descriptor.fileSize);
    writeCommon(writer, host, clipboard, request);
    writer.string(path);
    writeEntry(writer, descriptor);
    writer.integer(offset, 8);
    writer.integer(count, 4);
}

Bytes clipboardFrame(const std::string& host, const Bytes& body, const Bytes& keyId, const Bytes& key,
                     std::string* error) {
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
    if (name == "ClipboardUpdatePacket")
        return ClipboardPacketKind::Update;
    if (name == "FormatDataPacket")
        return ClipboardPacketKind::FormatData;
    if (name == "GetFormatDataPacket")
        return ClipboardPacketKind::GetFormatData;
    if (name == "ErrorPacket")
        return ClipboardPacketKind::Error;
    if (name == "FileDescriptorsPacket")
        return ClipboardPacketKind::FileDescriptors;
    if (name == "FileDataPacket")
        return ClipboardPacketKind::FileData;
    if (name == "GetFileDataPacket")
        return ClipboardPacketKind::GetFileData;
    if (name == "GetFileDescriptorsPacket")
        return ClipboardPacketKind::GetFileDescriptors;
    if (name == "GetFolderFileDescriptorsPacket")
        return ClipboardPacketKind::GetFolderFileDescriptors;
    return ClipboardPacketKind::Unknown;
}

bool isClipboardPacket(const std::string& name) {
    return classifyClipboardPacket(name) != ClipboardPacketKind::Unknown;
}

core::Result<ClipboardUpdatePayload> parseClipboardUpdatePayloadResult(const Bytes& payload) {
    return parseChecked<ClipboardUpdatePayload>(payload, [](WireCursor& reader, auto& parsed) {
        parsed.hostName = readBoundedStr(reader);
        parsed.clipboardId = readBoundedStr(reader);
        const auto count = reader.sizeT("clipboard field truncated");
        if (!reader.check(count <= 64 && count <= reader.remaining(), "clipboard format count exceeds limit"))
            return;
        for (std::uint64_t i = 0; i < count && reader.ok(); ++i)
            parsed.formats.push_back(readBoundedStr(reader));
    });
}

bool parseClipboardUpdatePayload(const Bytes& payload, ClipboardUpdatePayload* parsed) {
    auto result = parseClipboardUpdatePayloadResult(payload);
    if (!result)
        return false;
    if (parsed)
        *parsed = std::move(result.value());
    return true;
}

bool parseClipboardUpdatePayload(const Bytes& payload, std::string* host, std::string* clipboard,
                                 std::vector<std::string>* formats) {
    ClipboardUpdatePayload parsed;
    if (!parseClipboardUpdatePayload(payload, &parsed))
        return false;
    if (host)
        *host = std::move(parsed.hostName);
    if (clipboard)
        *clipboard = std::move(parsed.clipboardId);
    if (formats)
        *formats = std::move(parsed.formats);
    return true;
}

bool parseGetFormatDataPayload(const Bytes& payload, GetFormatDataPayload* parsed) {
    auto result = parseChecked<GetFormatDataPayload>(payload, [](WireCursor& reader, auto& value) {
        readCommon(reader, value);
        value.formatName = readBoundedStr(reader);
    });
    if (!result)
        return false;
    if (parsed)
        *parsed = std::move(result.value());
    return true;
}

bool parseGetFormatDataPayload(const Bytes& payload, std::string* host, std::string* clipboard, std::string* request,
                               std::string* format) {
    GetFormatDataPayload parsed;
    if (!parseGetFormatDataPayload(payload, &parsed))
        return false;
    if (host)
        *host = std::move(parsed.hostName);
    if (clipboard)
        *clipboard = std::move(parsed.clipboardId);
    if (request)
        *request = std::move(parsed.requestId);
    if (format)
        *format = std::move(parsed.formatName);
    return true;
}

core::Result<FormatDataPayload> parseFormatDataPayloadResult(const Bytes& payload) {
    return parseChecked<FormatDataPayload>(payload, [](WireCursor& reader, auto& parsed) {
        readCommon(reader, parsed);
        parsed.formatName = readBoundedStr(reader);
        parsed.data = readBuffer(reader, kMaxClipboardTextSize, parsed.dataEndianness);
    });
}

bool parseFormatDataPayload(const Bytes& payload, FormatDataPayload* parsed) {
    auto result = parseFormatDataPayloadResult(payload);
    if (!result)
        return false;
    if (parsed)
        *parsed = std::move(result.value());
    return true;
}

bool parseFormatDataPayload(const Bytes& payload, std::string* host, std::string* clipboard, std::string* request,
                            std::string* format, Bytes* data) {
    FormatDataPayload parsed;
    if (!parseFormatDataPayload(payload, &parsed))
        return false;
    if (host)
        *host = std::move(parsed.hostName);
    if (clipboard)
        *clipboard = std::move(parsed.clipboardId);
    if (request)
        *request = std::move(parsed.requestId);
    if (format)
        *format = std::move(parsed.formatName);
    if (data)
        *data = std::move(parsed.data);
    return true;
}

core::Result<FileDescriptorsPayload> parseFileDescriptorsPayloadResult(const Bytes& payload) {
    return parseChecked<FileDescriptorsPayload>(payload, [](WireCursor& reader, auto& parsed) {
        readCommon(reader, parsed);
        const auto count = reader.sizeT("clipboard field truncated");
        if (!reader.check(count <= kMaxClipboardFileCount && count <= reader.remaining(),
                          "clipboard descriptor count exceeds limit"))
            return;
        for (std::uint64_t i = 0; i < count && reader.ok(); ++i) {
            auto path = readBoundedStr(reader);
            reader.check(isValidPath(path), "clipboard path invalid");
            auto desc = readEntry(reader);
            desc.filePath = std::move(path);
            parsed.descriptors.push_back(std::move(desc));
        }
        const auto os = reader.byte("clipboard field truncated");
        reader.check(os <= 3, "clipboard sender OS invalid");
        parsed.senderOS = static_cast<ClipboardSenderOS>(os);
    });
}

core::Result<GetFileDescriptorsPayload> parseGetFileDescriptorsPayloadResult(const Bytes& payload) {
    return parseChecked<GetFileDescriptorsPayload>(payload, [](WireCursor& reader, auto& parsed) {
        readCommon(reader, parsed);
        parsed.topLevelOnly = reader.boolean("clipboard bool invalid");
    });
}

core::Result<GetFolderFileDescriptorsPayload> parseGetFolderFileDescriptorsPayloadResult(const Bytes& payload) {
    return parseChecked<GetFolderFileDescriptorsPayload>(payload, [](WireCursor& reader, auto& parsed) {
        readCommon(reader, parsed);
        parsed.folderPath = readBoundedStr(reader);
        reader.check(isValidPath(parsed.folderPath), "clipboard path invalid");
        parsed.topLevelOnly = reader.boolean("clipboard bool invalid");
    });
}

core::Result<GetFileDataPayload> parseGetFileDataPayloadResult(const Bytes& payload) {
    return parseChecked<GetFileDataPayload>(payload,
                                            [](WireCursor& reader, auto& parsed) { readRange(reader, parsed); });
}

core::Result<FileDataPayload> parseFileDataPayloadResult(const Bytes& payload) {
    return parseChecked<FileDataPayload>(payload, [](WireCursor& reader, auto& parsed) {
        readRange(reader, parsed);
        if (!reader.ok())
            return;
        const auto maximum = std::min<std::uint64_t>(
            {parsed.requestedCount, parsed.descriptor.fileSize - parsed.offset, kMaxClipboardFileSize});
        parsed.data = readBuffer(reader, static_cast<std::size_t>(maximum), parsed.dataEndianness);
    });
}

core::Result<ErrorPayload> parseErrorPayloadResult(const Bytes& payload) {
    return parseChecked<ErrorPayload>(payload, [](WireCursor& reader, auto& parsed) {
        readCommon(reader, parsed);
        parsed.errorCode = static_cast<std::uint32_t>(reader.be(4, "clipboard field truncated"));
        parsed.message = readBoundedStr(reader, kMaxMessage);
        const auto count = reader.sizeT("clipboard field truncated");
        if (!reader.check(count <= kMaxTraceback && count <= reader.remaining() / 7,
                          "clipboard traceback count exceeds limit"))
            return;
        for (std::uint64_t i = 0; i < count && reader.ok(); ++i) {
            ClipboardTracebackLocation location;
            location.sourceFile = readBoundedStr(reader);
            location.function = readBoundedStr(reader);
            location.line = static_cast<std::uint32_t>(reader.be(4, "clipboard field truncated"));
            location.buildTime = readBoundedStr(reader);
            parsed.traceback.push_back(std::move(location));
        }
    });
}

Bytes makeClipboardUpdateBody(const std::string& host, const std::string& clipboard,
                              const std::vector<std::string>& formats) {
    return build("ClipboardUpdatePacket", [&](Writer& writer) {
        writer.check(formats.size() <= 64);
        writer.string(host);
        writer.string(clipboard);
        writer.size(formats.size());
        for (const auto& format : formats)
            writer.string(format);
    });
}

Bytes makeGetFormatDataBody(const std::string& host, const std::string& clipboard, const std::string& request,
                            const std::string& format) {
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
        writer.check(descriptors.size() <= kMaxClipboardFileCount && static_cast<unsigned>(senderOS) <= 3);
        writeCommon(writer, host, clipboard, request);
        writer.size(descriptors.size());
        for (const auto& desc : descriptors) {
            const auto& path = desc.filePath.empty() ? desc.fileName : desc.filePath;
            writer.check(isValidPath(path));
            writer.string(path);
            writeEntry(writer, desc);
        }
        writer.byte(static_cast<std::uint8_t>(senderOS));
    });
}

Bytes makeGetFileDescriptorsBody(const std::string& host, const std::string& clipboard, const std::string& request,
                                 bool topLevelOnly) {
    return build("GetFileDescriptorsPacket", [&](Writer& writer) {
        writeCommon(writer, host, clipboard, request);
        writer.byte(topLevelOnly);
    });
}

Bytes makeGetFolderFileDescriptorsBody(const std::string& host, const std::string& clipboard,
                                       const std::string& request, const std::string& path, bool topLevelOnly) {
    return build("GetFolderFileDescriptorsPacket", [&](Writer& writer) {
        writer.check(isValidPath(path));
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
        writer.check(error.traceback.size() <= kMaxTraceback);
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
    if (data.size() > std::numeric_limits<std::uint32_t>::max())
        return {};
    return makeFileDataBody(host, clipboard, request, path, descriptor, data, offset,
                            static_cast<std::uint32_t>(data.size()));
}

Bytes makeFileDataBody(const std::string& host, const std::string& clipboard, const std::string& request,
                       const std::string& path, const FileDescriptor& descriptor, const Bytes& data,
                       std::uint64_t offset, std::uint32_t requestedCount) {
    return build("FileDataPacket", [&](Writer& writer) {
        writeRange(writer, host, clipboard, request, path, descriptor, offset, requestedCount);
        writer.check(data.size() <= requestedCount && data.size() <= descriptor.fileSize - offset);
        writeBuffer(writer, data);
    });
}

Bytes makeClipboardUpdateFrame(const std::string& host, const std::string& clipboard,
                               const std::vector<std::string>& formats, const Bytes& keyId, const Bytes& key,
                               std::string* error) {
    return clipboardFrame(host, makeClipboardUpdateBody(host, clipboard, formats), keyId, key, error);
}

Bytes makeGetFormatDataFrame(const std::string& host, const std::string& clipboard, const std::string& request,
                             const std::string& format, const Bytes& keyId, const Bytes& key, std::string* error) {
    return clipboardFrame(host, makeGetFormatDataBody(host, clipboard, request, format), keyId, key, error);
}

Bytes makeFormatDataFrame(const std::string& host, const std::string& clipboard, const std::string& request,
                          const std::string& format, const Bytes& data, const Bytes& keyId, const Bytes& key,
                          std::string* error) {
    return clipboardFrame(host, makeFormatDataBody(host, clipboard, request, format, data), keyId, key, error);
}

Bytes makeFileDescriptorsFrame(const std::string& host, const std::string& clipboard, const std::string& request,
                               const std::vector<FileDescriptor>& descriptors, const Bytes& keyId, const Bytes& key,
                               std::string* error) {
    return clipboardFrame(host, makeFileDescriptorsBody(host, clipboard, request, descriptors), keyId, key, error);
}

Bytes makeGetFileDescriptorsFrame(const std::string& host, const std::string& clipboard, const std::string& request,
                                  const Bytes& keyId, const Bytes& key, std::string* error) {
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
    return clipboardFrame(host, makeGetFileDataBody(host, clipboard, request, path, descriptor, offset, requestedCount),
                          keyId, key, error);
}

Bytes makeFileDataFrame(const std::string& host, const std::string& clipboard, const std::string& request,
                        const std::string& path, const FileDescriptor& descriptor, const Bytes& data,
                        const Bytes& keyId, const Bytes& key, std::string* error, std::uint64_t offset) {
    return clipboardFrame(host, makeFileDataBody(host, clipboard, request, path, descriptor, data, offset), keyId, key,
                          error);
}

Bytes makeFileDataFrame(const std::string& host, const std::string& clipboard, const std::string& request,
                        const std::string& path, const FileDescriptor& descriptor, const Bytes& data,
                        std::uint64_t offset, std::uint32_t requestedCount, const Bytes& keyId, const Bytes& key,
                        std::string* error) {
    return clipboardFrame(host,
                          makeFileDataBody(host, clipboard, request, path, descriptor, data, offset, requestedCount),
                          keyId, key, error);
}

}  // namespace logi::flow::lib
