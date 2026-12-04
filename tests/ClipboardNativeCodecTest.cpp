#include "logi/flow/lib/ClipboardInflate.hpp"
#include "logi/flow/lib/FlowProtocol.hpp"
#include "logi/flow/lib/GlobalDataReassembler.hpp"
#include "logi/flow/lib/PlaintextPacket.hpp"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>
#include <string_view>
#include <zlib.h>

namespace {
namespace flow = logi::flow::lib;
using flow::Bytes;

void require(bool value, const char* message) {
    if (!value)
        throw std::runtime_error(message);
}

// Independent bounded native-schema model, not the production serializers or
// thekogans. Evidence: developer-notes/clipboard-protocol-audit.md: native clipboard codecs
// 0x14142b520/8d0, 0x141422680/b70, 0x14142cc70/d060, 0x141429a30/dd0,
// Directory::Entry 0x1421e8d40/ea3e0, Buffer 0x1421d1200/1750,
// Exception 0x1421cc5e0. These generated fixtures contain no captured content.
void integer(Bytes& out, std::uint64_t value, unsigned width) {
    for (unsigned i = width; i > 0; --i)
        out += char(value >> (8 * (i - 1)));
}

void size(Bytes& out, std::uint64_t value) {
    unsigned width = 1;
    while (width < 9 && value >= (std::uint64_t(1) << (7 * width)))
        ++width;
    if (width == 9) {
        out += '\0';
        integer(out, value, 8);
    } else {
        auto encoded = ((value << 1) | 1) << (width - 1);
        for (unsigned i = 0; i < width; ++i) {
            out += char(encoded);
            encoded >>= 8;
        }
    }
}

void string(Bytes& out, std::string_view value) {
    size(out, value.size());
    out += value;
}

Bytes common() {
    Bytes out;
    string(out, "sender");
    string(out, "opaque clipboard id");
    string(out, "request-1");
    return out;
}

Bytes fars(std::string_view name, const Bytes& payload, unsigned version = 1) {
    Bytes out = "FARS";
    string(out, name);
    integer(out, version, 2);
    size(out, payload.size());
    return out + payload;
}

struct Reader {
    std::string_view in;
    std::string_view take(std::uint64_t n) {
        require(n <= in.size(), "model field truncated");
        const auto result = in.substr(0, static_cast<std::size_t>(n));
        in.remove_prefix(static_cast<std::size_t>(n));
        return result;
    }
    unsigned byte() { return static_cast<unsigned char>(take(1)[0]); }
    std::uint64_t integer(unsigned width) {
        std::uint64_t result = 0;
        for (unsigned i = 0; i < width; ++i)
            result = (result << 8) | byte();
        return result;
    }
    std::uint64_t size() {
        const auto first = byte();
        if (!first)
            return integer(8);
        unsigned width = 1;
        while (!(first & (1u << (width - 1))))
            ++width;
        std::uint64_t result = first;
        for (unsigned i = 1; i < width; ++i)
            result |= std::uint64_t(byte()) << (8 * i);
        return result >> width;
    }
    Bytes string() { return Bytes(take(size())); }
};

Bytes payload(const Bytes& body, const char* name) {
    Reader reader{body};
    require(reader.take(4) == "FARS" && reader.string() == name && reader.integer(2) == 1,
            "builder FARS schema mismatch");
    auto result = reader.take(reader.size());
    require(reader.in.empty(), "builder trailing FARS bytes");
    return Bytes(result);
}

Bytes entry(std::uint64_t fullSize, unsigned fs = 0, unsigned type = 1) {
    Bytes out;
    out += char(fs);
    out += char(type);
    string(out, "item.bin");
    integer(out, fs == 0 ? 0x20 : 0100644, 4);
    integer(out, std::uint64_t(-100), 8);  // creation/status, signed Unix seconds
    integer(out, 200, 8);                  // access BEFORE modification
    integer(out, 300, 8);
    size(out, fullSize);
    return fars("Directory::Entry", out);
}

Bytes descriptors(std::uint64_t fullSize, unsigned fs = 0, unsigned type = 1, unsigned os = 1) {
    auto out = common();
    size(out, 1);
    string(out, "C:\\synthetic\\item.bin");
    out += entry(fullSize, fs, type);
    out += char(os);
    return out;
}

Bytes range(std::uint64_t fullSize, std::uint64_t offset, std::uint32_t count) {
    auto out = common();
    string(out, "C:\\synthetic\\item.bin");
    out += entry(fullSize);
    integer(out, offset, 8);
    integer(out, count, 4);
    return out;
}

// Literal zlib stored block + independently computed Adler32. No production
// compressor is used to generate incoming fixtures, including binary/empty data.
Bytes zlibStored(const Bytes& raw) {
    require(raw.size() <= 65535, "test zlib block too large");
    Bytes out("\x78\x01\x01", 3);
    const auto n = static_cast<std::uint16_t>(raw.size());
    out += char(n);
    out += char(n >> 8);
    out += char(~n);
    out += char((~n) >> 8);
    out += raw;
    std::uint32_t a = 1, b = 0;
    for (unsigned char c : raw) {
        a = (a + c) % 65521;
        b = (b + a) % 65521;
    }
    integer(out, (b << 16) | a, 4);
    return out;
}

Bytes buffer(const Bytes& used, unsigned endian = 2, unsigned prefix = 0, unsigned slack = 0,
             std::string_view allocator = "DefaultAllocator") {
    Bytes out;
    out += char(endian);
    size(out, prefix + used.size() + slack);
    size(out, prefix);
    size(out, prefix + used.size());
    string(out, allocator);
    out += Bytes(prefix, 'p') + used + Bytes(slack, 's');
    return out;
}

Bytes formatDataFixture(const Bytes& buf, std::string_view name = "image") {
    auto out = common();
    string(out, name);
    return out + buf;
}

Bytes modelInflateBuiltBuffer(Reader& reader) {
    require(reader.byte() == 2, "builder Buffer endian wrong");
    const auto length = reader.size();
    require(length < 100000 && reader.size() == 0 && reader.size() == length, "builder Buffer offsets wrong");
    require(reader.string() == "DefaultAllocator", "builder allocator wrong");
    const auto compressed = reader.take(length);
    Bytes decoded(100000, '\0');
    uLongf decodedSize = decoded.size();
    require(uncompress(reinterpret_cast<Bytef*>(decoded.data()), &decodedSize,
                       reinterpret_cast<const Bytef*>(compressed.data()), compressed.size()) == Z_OK,
            "native-model zlib rejected builder data");
    decoded.resize(decodedSize);
    require(reader.in.empty(), "builder Buffer trailing bytes");
    return decoded;
}

template <class Parse>
void truncated(const Bytes& fixture, Parse parse) {
    for (std::size_t i = 0; i < fixture.size(); ++i)
        require(!parse(fixture.substr(0, i)), "truncated native fixture accepted");
    require(!parse(fixture + "x"), "native fixture suffix accepted");
}

void testDescriptors() {
    for (unsigned fs = 0; fs <= 1; ++fs) {
        for (unsigned type = 0; type <= 3; ++type) {
            for (unsigned os = 0; os <= 3; ++os) {
                const auto fixture = descriptors(0x100000001ULL, fs, type, os);
                auto parsed = flow::parseFileDescriptorsPayloadResult(fixture);
                require(bool(parsed), "native FileDescriptors rejected");
                const auto& result = parsed.value();
                require(static_cast<unsigned>(result.senderOS) == os && result.descriptors.size() == 1,
                        "senderOS/count wrong");
                const auto& d = result.descriptors.front();
                require(d.fileSystem == fs && d.entryType == type && d.fileSize == 0x100000001ULL &&
                            d.creationTime == -100 && d.lastAccessTime == 200 && d.lastWriteTime == 300,
                        "native Directory enums/dates/size wrong");
                require(fs == 0 ? d.attributes == 0x20 : d.mode == 0100644, "filesystem branch wrong");
                require(d.sourceDevice == 0 && d.sourceInode == 0, "local identity read from wire");
                const auto built = flow::makeFileDescriptorsBody(result.hostName, result.clipboardId, result.requestId,
                                                                 result.descriptors, result.senderOS);
                require(payload(built, "FileDescriptorsPacket") == fixture, "native descriptor writer mismatch");
                if (fs == 0 && type == 1 && os == 1)
                    truncated(fixture, flow::parseFileDescriptorsPayloadResult);
            }
        }
    }
    auto parsed = flow::parseFileDescriptorsPayloadResult(descriptors(1));
    auto d = parsed.value().descriptors.front();
    d.sourceDevice = 123;
    d.sourceInode = 456;
    const auto built = flow::makeFileDescriptorsBody("sender", "opaque clipboard id", "request-1", {d});
    require(payload(built, "FileDescriptorsPacket") == descriptors(1, 0, 1, 2),
            "default Linux OS or local-only source identity serialization wrong");
    require(d.sourceDevice == 123 && d.sourceInode == 456, "builder changed local identity");
    require(!flow::parseFileDescriptorsPayloadResult(descriptors(1, 2)), "bad filesystem accepted");
    require(!flow::parseFileDescriptorsPayloadResult(descriptors(1, 0, 4)), "bad entry type accepted");
    require(!flow::parseFileDescriptorsPayloadResult(descriptors(1, 0, 1, 4)), "bad senderOS accepted");
    auto huge = common();
    size(huge, std::numeric_limits<std::uint64_t>::max());
    require(!flow::parseFileDescriptorsPayloadResult(huge), "unbounded descriptor vector accepted");
    auto empty = common();
    size(empty, 0);
    empty += '\2';
    auto emptyParsed = flow::parseFileDescriptorsPayloadResult(empty);
    require(bool(emptyParsed) && emptyParsed.value().descriptors.empty(), "empty descriptor list rejected");
    require(bool(flow::parseFileDescriptorsPayloadResult(descriptors(std::numeric_limits<std::uint64_t>::max()))),
            "nine-byte full-size SizeT rejected");
}

void testRanges() {
    constexpr std::uint64_t full = 8 * 1024 * 1024 + 1;
    for (const auto [offset, count] :
         {std::pair<std::uint64_t, std::uint32_t>{0, full - 1}, {full - 1, 1}, {full, 0}, {full - 1, 100}}) {
        const auto fixture = range(full, offset, count);
        auto parsed = flow::parseGetFileDataPayloadResult(fixture);
        require(bool(parsed) && parsed.value().offset == offset && parsed.value().requestedCount == count &&
                    parsed.value().descriptor.fileSize == full,
                "native range request rejected/misread");
        const auto& p = parsed.value();
        require(payload(flow::makeGetFileDataBody(p.hostName, p.clipboardId, p.requestId, p.filePath, p.descriptor,
                                                  p.offset, p.requestedCount),
                        "GetFileDataPacket") == fixture,
                "range request writer wrong");
        const Bytes data = offset < full && count != 0 ? "Z" : "";
        const auto reply = fixture + buffer(zlibStored(data));
        auto replyParsed = flow::parseFileDataPayloadResult(reply);
        require(bool(replyParsed) && replyParsed.value().data == data && replyParsed.value().requestedCount == count,
                "native range response rejected/misread");
        auto body = flow::makeFileDataBody(p.hostName, p.clipboardId, p.requestId, p.filePath, p.descriptor, data,
                                           offset, count);
        const auto builtPayload = payload(body, "FileDataPacket");
        require(builtPayload.starts_with(fixture), "reply did not echo offset/requested count");
        Reader reader{std::string_view(builtPayload).substr(fixture.size())};
        require(modelInflateBuiltBuffer(reader) == data, "reply compression wrong");
        truncated(fixture, flow::parseGetFileDataPayloadResult);
        truncated(reply, flow::parseFileDataPayloadResult);
    }
    auto parsed = flow::parseGetFileDataPayloadResult(range(0x100000001ULL, 0x100000000ULL, 1));
    require(bool(parsed), "64-bit offset/full size rejected");
    auto d = parsed.value().descriptor;
    require(payload(flow::makeGetFileDataBody("sender", "opaque clipboard id", "request-1", d.filePath, d),
                    "GetFileDataPacket") == range(d.fileSize, 0, 8 * 1024 * 1024),
            "default request is not bounded to native 8 MiB cache range");
    require(
        payload(flow::makeGetFileDataBody("sender", "opaque clipboard id", "request-1", d.filePath, d, d.fileSize - 1),
                "GetFileDataPacket") == range(d.fileSize, d.fileSize - 1, 1),
        "default tail request does not clamp count to remaining bytes");
    require(!flow::makeGetFileDataBody("h", "c", "r", d.filePath, d, d.fileSize + 1).size(),
            "default request beyond EOF accepted");
    require(!flow::parseGetFileDataPayloadResult(range(10, 11, 1)), "offset past EOF accepted");
    require(!flow::parseFileDataPayloadResult(range(10, 0, 1) + buffer(zlibStored("AB"))),
            "response larger than requested count accepted");
    require(!flow::parseFileDataPayloadResult(range(10, 9, 100) + buffer(zlibStored("AB"))),
            "response beyond EOF accepted");
    require(!flow::parseFileDataPayloadResult(range(10, 0, 10) + buffer("raw")), "raw file data accepted");
    require(!flow::makeFileDataBody("h", "c", "r", d.filePath, d, "AB", 0, 1).size(),
            "builder ignored requested count");
    auto emptyRequest = flow::parseGetFileDataPayloadResult(range(0, 0, 0));
    require(bool(emptyRequest), "empty-file range rejected");
    auto emptyResponse = flow::parseFileDataPayloadResult(range(0, 0, 0) + buffer(zlibStored("")));
    require(bool(emptyResponse) && emptyResponse.value().data.empty(), "empty-file response rejected");
}

void testCompressionAndBuffer() {
    const Bytes binary("A\0B\xff", 4);
    for (const auto name : {"image", "application/custom", "text/plain"}) {
        for (unsigned endian = 0; endian <= 2; ++endian) {
            for (const auto allocator : {"DefaultAllocator", "thekogans::util::DefaultAllocator"}) {
                const auto fixture = formatDataFixture(buffer(zlibStored(binary), endian, 3, 7, allocator), name);
                auto parsed = flow::parseFormatDataPayloadResult(fixture);
                require(bool(parsed) && parsed.value().data == binary && parsed.value().dataEndianness == endian,
                        "nontext zlib, Buffer offsets/slack, endian or safe allocator misread");
                truncated(fixture, flow::parseFormatDataPayloadResult);
            }
        }
        const auto built = payload(flow::makeFormatDataBody("sender", "opaque clipboard id", "request-1", name, binary),
                                   "FormatDataPacket");
        const auto prefix = formatDataFixture({}, name);
        require(built.starts_with(prefix), "FormatData common fields wrong");
        Reader reader{std::string_view(built).substr(prefix.size())};
        require(modelInflateBuiltBuffer(reader) == binary, "nontext builder sent raw bytes");
    }
    const auto compressed = zlibStored(binary);
    auto smallWindow = compressed;
    smallWindow[0] = '\x08';
    smallWindow[1] = '\x1d';  // valid 256-byte-window zlib header
    require(flow::inflateClipboardPayloadChecked(smallWindow, binary.size()) == binary,
            "valid non-0x78 zlib header rejected");
    require(flow::inflateClipboardPayloadChecked(compressed, binary.size()) == binary, "literal zlib rejected");
    require(!flow::inflateClipboardPayloadChecked(compressed, binary.size() - 1), "inflate bound ignored");
    require(flow::inflateClipboardPayloadChecked(zlibStored(""), 0) == Bytes{}, "valid empty zlib rejected");
    for (std::size_t i = 0; i < compressed.size(); ++i)
        require(!flow::inflateClipboardPayloadChecked(compressed.substr(0, i), 20), "truncated zlib accepted");
    require(!flow::inflateClipboardPayloadChecked(compressed + "x", 20), "zlib trailing bytes accepted");
    require(!flow::inflateClipboardPayloadChecked(compressed + compressed, 20), "concatenated zlib accepted");
    auto corrupt = compressed;
    corrupt.back() ^= 1;
    require(!flow::inflateClipboardPayloadChecked(corrupt, 20), "checksum failure accepted");
    require(!flow::inflateClipboardPayloadChecked(compressed.substr(2, compressed.size() - 6), 20),
            "raw DEFLATE accepted");
    require(!flow::parseFormatDataPayloadResult(formatDataFixture(buffer("raw"))), "raw nontext accepted");
    require(!flow::parseFormatDataPayloadResult(formatDataFixture(buffer(compressed + "x"))),
            "unused zlib suffix accepted");
    require(!flow::parseFormatDataPayloadResult(formatDataFixture(buffer(compressed, 3))), "bad endian accepted");
    require(!flow::parseFormatDataPayloadResult(formatDataFixture(buffer(compressed, 2, 0, 0, "EvilAllocator"))),
            "peer-selected arbitrary allocator accepted");
    auto malformed = Bytes(1, '\2');
    size(malformed, 1);
    size(malformed, 2);
    size(malformed, 1);
    string(malformed, "DefaultAllocator");
    malformed += 'x';
    require(!flow::parseFormatDataPayloadResult(formatDataFixture(malformed)), "read > write offset accepted");
    malformed = Bytes(1, '\2');
    size(malformed, 1);
    size(malformed, 0);
    size(malformed, 2);
    string(malformed, "DefaultAllocator");
    malformed += 'x';
    require(!flow::parseFormatDataPayloadResult(formatDataFixture(malformed)), "write > allocation accepted");
    malformed = Bytes(1, '\2');
    size(malformed, std::numeric_limits<std::uint64_t>::max());
    size(malformed, 0);
    size(malformed, 0);
    string(malformed, "DefaultAllocator");
    require(!flow::parseFormatDataPayloadResult(formatDataFixture(malformed)), "unbounded Buffer accepted");
    require(bool(flow::parseFormatDataPayloadResult(formatDataFixture(buffer("")))),
            "native empty-used Buffer rejected");
    const auto emptyBuilt = payload(flow::makeFormatDataBody("sender", "opaque clipboard id", "request-1", "image", ""),
                                    "FormatDataPacket");
    Reader emptyReader{std::string_view(emptyBuilt).substr(formatDataFixture({}).size())};
    require(modelInflateBuiltBuffer(emptyReader).empty(), "empty builder did not produce valid zlib");
}

void testRequestsAndExceptions() {
    for (bool topLevel : {false, true}) {
        const auto root = common() + char(topLevel);
        auto parsed = flow::parseGetFileDescriptorsPayloadResult(root);
        require(bool(parsed) && parsed.value().topLevelOnly == topLevel, "root topLevelOnly misread");
        require(payload(flow::makeGetFileDescriptorsBody("sender", "opaque clipboard id", "request-1", topLevel),
                        "GetFileDescriptorsPacket") == root,
                "root topLevelOnly writer wrong");
        auto folder = common();
        string(folder, "C:\\synthetic");
        folder += char(topLevel);
        auto folderParsed = flow::parseGetFolderFileDescriptorsPayloadResult(folder);
        require(bool(folderParsed) && folderParsed.value().folderPath == "C:\\synthetic" &&
                    folderParsed.value().topLevelOnly == topLevel,
                "folder request misread");
        require(payload(flow::makeGetFolderFileDescriptorsBody("sender", "opaque clipboard id", "request-1",
                                                               "C:\\synthetic", topLevel),
                        "GetFolderFileDescriptorsPacket") == folder,
                "folder request writer wrong");
        truncated(root, flow::parseGetFileDescriptorsPayloadResult);
        truncated(folder, flow::parseGetFolderFileDescriptorsPayloadResult);
    }
    require(!flow::parseGetFileDescriptorsPayloadResult(common() + '\2'), "invalid bool accepted");
    auto exception = common();
    integer(exception, 0x80070005u, 4);
    string(exception, "permission denied");
    size(exception, 1);
    string(exception, "provider.cpp");
    string(exception, "GetFileData");
    integer(exception, 123, 4);
    string(exception, "synthetic-build");
    auto parsed = flow::parseErrorPayloadResult(exception);
    require(bool(parsed) && parsed.value().errorCode == 0x80070005u && parsed.value().message == "permission denied" &&
                parsed.value().traceback.size() == 1 && parsed.value().traceback[0].sourceFile == "provider.cpp" &&
                parsed.value().traceback[0].function == "GetFileData" && parsed.value().traceback[0].line == 123 &&
                parsed.value().traceback[0].buildTime == "synthetic-build",
            "native exception structure wrong");
    require(payload(flow::makeErrorBody(parsed.value()), "ErrorPacket") == exception, "exception writer wrong");
    truncated(exception, flow::parseErrorPayloadResult);
    auto huge = common();
    integer(huge, 0, 4);
    string(huge, "");
    size(huge, 65);
    require(!flow::parseErrorPayloadResult(huge), "unbounded traceback accepted");
    huge = common();
    integer(huge, 0, 4);
    size(huge, std::numeric_limits<std::uint64_t>::max());
    require(!flow::parseErrorPayloadResult(huge), "unbounded exception message accepted");
}

void testAllocationAndNestedBounds() {
    Bytes huge;
    size(huge, std::numeric_limits<std::uint64_t>::max());
    require(!flow::parseClipboardUpdatePayloadResult(huge), "unbounded host string accepted");
    flow::GetFormatDataPayload parsed;
    require(!flow::parseGetFormatDataPayload(huge, &parsed), "unbounded request string accepted");
    auto update = Bytes{};
    string(update, "h");
    string(update, "c");
    size(update, 65);
    require(!flow::parseClipboardUpdatePayloadResult(update), "unbounded format count accepted");
    auto overlong = Bytes{};
    string(overlong, Bytes(4097, 'x'));
    string(overlong, "c");
    size(overlong, 0);
    require(!flow::parseClipboardUpdatePayloadResult(overlong), "over-limit complete host string accepted");
    overlong = common();
    size(overlong, 1);
    string(overlong, Bytes(4097, 'x'));
    overlong += entry(1);
    overlong += '\1';
    require(!flow::parseFileDescriptorsPayloadResult(overlong), "over-limit complete path accepted");
    auto base = common();
    size(base, 1);
    string(base, "path");
    auto bad = Bytes("FARS");
    size(bad, std::numeric_limits<std::uint64_t>::max());
    require(!flow::parseFileDescriptorsPayloadResult(base + bad), "unbounded nested class name accepted");
    bad = "FARS";
    string(bad, "Directory::Entry");
    integer(bad, 1, 2);
    size(bad, std::numeric_limits<std::uint64_t>::max());
    require(!flow::parseFileDescriptorsPayloadResult(base + bad), "unbounded nested FARS length accepted");
    auto validEntry = entry(1);
    Reader reader{validEntry};
    reader.take(4);
    reader.string();
    reader.integer(2);
    const auto entryPayload = Bytes(reader.take(reader.size()));
    require(!flow::parseFileDescriptorsPayloadResult(base + fars("Directory::Entry", entryPayload + "x") + '\1'),
            "nested entry trailing bytes accepted");
    require(!flow::parseFileDescriptorsPayloadResult(base + fars("Directory::Entry", entryPayload, 2) + '\1'),
            "unsupported entry version accepted");
    require(!flow::parseFileDescriptorsPayloadResult(base + fars("Other", entryPayload) + '\1'),
            "wrong nested class accepted");
    auto request = common();
    string(request, "image");
    require(flow::parseGetFormatDataPayload(request, &parsed), "native GetFormatData rejected");
    require(!flow::parseGetFormatDataPayload(request + "x", &parsed), "GetFormatData suffix accepted");
}

Bytes readNativeFragment(const Bytes& farsPayload, std::uint64_t expectedNumber, std::uint64_t expectedCount) {
    Reader reader{farsPayload};
    require(reader.string() == "sender", "native fragment sender changed");
    require(reader.size() == expectedNumber && reader.size() == expectedCount, "native fragment order/count wrong");
    require(reader.byte() == 2, "fragment Buffer endianness wrong");
    const auto capacity = reader.size();
    const auto readOffset = reader.size();
    const auto writeOffset = reader.size();
    require(readOffset <= writeOffset && writeOffset <= capacity, "fragment Buffer offsets invalid");
    require(reader.string() == "DefaultAllocator", "fragment allocator changed");
    const auto allocated = reader.take(capacity);
    require(reader.in.empty(), "fragment envelope has trailing bytes");
    return Bytes(allocated.substr(readOffset, writeOffset - readOffset));
}

void testOutboundGlobalDataFragmentation() {
    constexpr std::size_t fullSize = 8 * 1024 * 1024 + 37;
    constexpr std::uint32_t requestedCount = 8 * 1024 * 1024;
    flow::FileDescriptor descriptor;
    descriptor.fileSystem = flow::FileDescriptor::POSIX;
    descriptor.entryType = flow::FileDescriptor::File;
    descriptor.fileName = "LOGI-FLOW-TEST-item.bin";
    descriptor.filePath = "/tmp/LOGI-FLOW-TEST-item.bin";
    descriptor.fileSize = fullSize;
    descriptor.mode = 0100644;

    Bytes data(requestedCount, '\0');
    std::mt19937 random(0x4c4f4749u);
    for (auto& byte : data)
        byte = static_cast<char>(random() & 0xff);
    const Bytes sessionKeyId(32, 'I');
    const Bytes sessionKey(32, 'K');
    std::string error;
    const Bytes wire = flow::makeFileDataFrame("sender", "clipboard", "range-1", descriptor.filePath, descriptor, data,
                                               0, requestedCount, sessionKeyId, sessionKey, &error);
    require(!wire.empty(), "large FileData frame construction failed");

    flow::GlobalDataReassembler reassembler;
    Bytes nativeReassembled;
    Bytes stream = wire;
    std::size_t frameCount = 0;
    while (!stream.empty()) {
        Bytes raw;
        require(flow::takeOneFrame(&stream, &raw), "outbound GlobalData fragment frame truncated");
        flow::Frame frame;
        require(flow::parseMarconiFrame(raw, &frame, &error), "outbound fragment Marconi frame invalid");
        Bytes plaintext;
        require(flow::decryptAesGcm(frame, sessionKey, &plaintext, &error), "outbound fragment decrypt failed");
        const auto packet = flow::parsePlaintextFarsPacket(plaintext);
        require(packet.parsed() && packet.klass() == "GlobalDataPacket", "fragment is not GlobalDataPacket");
        const auto fragmentPayload = payload(packet.body, "GlobalDataPacket");
        Reader header{fragmentPayload};
        require(header.string() == "sender", "fragment sender mismatch");
        const auto number = header.size();
        const auto count = header.size();
        if (frameCount == 0)
            require(count > 1, "8-MiB response was not split into multiple GlobalData fragments");
        require(number == frameCount + 1, "outbound GlobalData fragment numbering skipped");
        nativeReassembled += readNativeFragment(fragmentPayload, number, count);
        auto accepted = reassembler.accept(fragmentPayload);
        require(bool(accepted), "native-shaped outbound fragment rejected by Linux reassembler");
        ++frameCount;
        if (accepted.value()) {
            require(frameCount == count && stream.empty(), "GlobalData completed before its final fragment");
            require(nativeReassembled == flow::makeFileDataBody("sender", "clipboard", "range-1", descriptor.filePath,
                                                                descriptor, data, 0, requestedCount),
                    "independent native Buffer concatenation did not restore the inner FARS packet");
            require(accepted.value()->inner.klass == "FileDataPacket", "reassembled class mismatch");
            auto parsed = flow::parseFileDataPayloadResult(accepted.value()->inner.payload);
            require(bool(parsed) && parsed.value().requestedCount == requestedCount &&
                        parsed.value().descriptor.fileSize == fullSize && parsed.value().data == data,
                    "reassembled large FileData range differs from source bytes");
        } else {
            require(number < count, "last GlobalData fragment did not complete reassembly");
        }
    }
    require(frameCount == 9, "1-MiB sender policy did not yield the expected bounded fragment count");

    const auto body = flow::makeFormatDataBody("sender", "clipboard", "small", "text/plain", "hello");
    for (const auto bound : {body.size(), body.size() - 1, std::size_t(1)}) {
        const auto frames = flow::makeGlobalDataFrames("sender", body, sessionKeyId, sessionKey, &error, bound);
        require(frames.size() == (body.size() + bound - 1) / bound, "fragment boundary/count mismatch");
        Bytes restored;
        for (std::size_t i = 0; i < frames.size(); ++i) {
            flow::Frame frame;
            Bytes plaintext;
            require(flow::parseMarconiFrame(frames[i], &frame, &error) &&
                        flow::decryptAesGcm(frame, sessionKey, &plaintext, &error),
                    "boundary fragment decrypt failed");
            const auto packet = flow::parsePlaintextFarsPacket(plaintext);
            const auto fragment = payload(packet.body, "GlobalDataPacket");
            restored += readNativeFragment(fragment, i + 1, frames.size());
            if (frames.size() == 1) {
                require(packet.body == flow::makeGlobalDataBody("sender", body),
                        "single-fragment native envelope changed");
            }
        }
        require(restored == body, "fragment boundary dropped or duplicated bytes");
    }
    require(flow::makeGlobalDataFrames("sender", body, sessionKeyId, sessionKey, &error, 0).empty(),
            "zero fragment bound accepted");
    require(flow::makeGlobalDataFrames(std::string(1025, 'h'), body, sessionKeyId, sessionKey, &error).empty(),
            "oversized fragment host accepted");
    require(flow::makeGlobalDataFrames("sender", {}, sessionKeyId, sessionKey, &error).empty(),
            "empty fragment body accepted");
    require(flow::makeGlobalDataFrames("sender", Bytes(flow::kMaxGlobalDataFragments + 1, 'x'), sessionKeyId,
                                       sessionKey, &error, 1)
                .empty(),
            "excessive fragment count accepted");
}
}  // namespace

int main() {
    try {
        testDescriptors();
        testRanges();
        testCompressionAndBuffer();
        testRequestsAndExceptions();
        testAllocationAndNestedBounds();
        testOutboundGlobalDataFragmentation();
        std::cout << "Clipboard native codec tests passed\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << ex.what() << '\n';
        return 1;
    }
}
