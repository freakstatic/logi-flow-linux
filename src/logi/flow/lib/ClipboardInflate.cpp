// SPDX-License-Identifier: GPL-2.0-or-later

#include "logi/flow/lib/ClipboardInflate.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <zlib.h>

namespace logi::flow::lib {

namespace {

// Keep decompressed payloads under the same bound as clipboard text transfers.
constexpr std::size_t kMaxInflatedSize = kMaxClipboardTextSize;

std::optional<Bytes> inflateWithWindow(const Bytes& input, std::size_t maxOutputBytes, int windowBits) {
    if (input.empty() || input.size() > std::numeric_limits<uInt>::max())
        return std::nullopt;

    z_stream stream{};
    if (inflateInit2(&stream, windowBits) != Z_OK)
        return std::nullopt;

    stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(input.data()));
    stream.avail_in = static_cast<uInt>(input.size());
    Bytes output;
    std::array<char, 64 * 1024> chunk{};
    int rc = Z_OK;
    while (rc == Z_OK) {
        stream.next_out = reinterpret_cast<Bytef*>(chunk.data());
        stream.avail_out = static_cast<uInt>(chunk.size());
        rc = inflate(&stream, Z_NO_FLUSH);
        const std::size_t produced = chunk.size() - stream.avail_out;
        if (produced > maxOutputBytes - output.size()) {
            inflateEnd(&stream);
            return std::nullopt;
        }
        output.append(chunk.data(), produced);
        if (rc == Z_OK && produced == 0 && stream.avail_in == 0) {
            rc = Z_DATA_ERROR;
            break;
        }
    }
    inflateEnd(&stream);
    if (rc != Z_STREAM_END)
        return std::nullopt;
    return output;
}

bool hasSupportedZlibHeader(const Bytes& data) {
    if (data.size() < 8 || static_cast<unsigned char>(data[0]) != 0x78)
        return false;
    const auto second = static_cast<unsigned char>(data[1]);
    return second == 0x9c || second == 0xda || second == 0x01 || second == 0x5e;
}

}  // namespace

Bytes inflateClipboardPayload(const Bytes& data) {
    return inflateClipboardPayload(data, kMaxInflatedSize);
}

Bytes inflateClipboardPayload(const Bytes& data, std::size_t maxOutputBytes) {
    auto inflated = inflateClipboardPayloadChecked(data, maxOutputBytes);
    return inflated ? std::move(*inflated) : Bytes{};
}

std::optional<Bytes> inflateClipboardPayloadChecked(const Bytes& data, std::size_t maxOutputBytes) {
    if (!hasSupportedZlibHeader(data))
        return std::nullopt;

    auto inflated = inflateWithWindow(data, maxOutputBytes, MAX_WBITS);
    if (inflated)
        return inflated;

    // Some captures use a raw DEFLATE body between a zlib header and Adler-32
    // trailer. Preserve that compatibility path, but verify the trailer
    // ourselves so a checksum failure is never mistaken for a valid payload.
    const Bytes rawDeflate(data.begin() + 2, data.end() - 4);
    auto rawInflated = inflateWithWindow(rawDeflate, maxOutputBytes, -MAX_WBITS);
    if (!rawInflated)
        return std::nullopt;

    const std::size_t trailerOffset = data.size() - 4;
    const std::uint32_t expectedChecksum =
        (std::uint32_t(static_cast<unsigned char>(data[trailerOffset])) << 24) |
        (std::uint32_t(static_cast<unsigned char>(data[trailerOffset + 1])) << 16) |
        (std::uint32_t(static_cast<unsigned char>(data[trailerOffset + 2])) << 8) |
        std::uint32_t(static_cast<unsigned char>(data[trailerOffset + 3]));
    uLong checksum = adler32(0L, Z_NULL, 0);
    std::size_t offset = 0;
    while (offset < rawInflated->size()) {
        const auto remaining = rawInflated->size() - offset;
        const auto chunkSize = std::min(remaining, static_cast<std::size_t>(std::numeric_limits<uInt>::max()));
        checksum = adler32(checksum, reinterpret_cast<const Bytef*>(rawInflated->data() + offset),
                           static_cast<uInt>(chunkSize));
        offset += chunkSize;
    }
    if (static_cast<std::uint32_t>(checksum) != expectedChecksum)
        return std::nullopt;
    return rawInflated;
}

Bytes deflateClipboardPayload(const Bytes& data) {
    if (data.size() > std::numeric_limits<uInt>::max())
        return {};

    z_stream stream{};
    // Use default compression level (Z_DEFAULT_COMPRESSION = -1) and
    // zlib wrapper (15 + 16 = 31) to produce a stream with the standard
    // 78 9c header that the Windows peer expects.
    if (deflateInit(&stream, Z_DEFAULT_COMPRESSION) != Z_OK)
        return {};

    stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(data.data()));
    stream.avail_in = static_cast<uInt>(data.size());

    Bytes out;
    out.resize(data.size() + 64);  // initial estimate
    std::size_t produced = 0;
    int rc = Z_OK;
    while (rc == Z_OK) {
        if (produced == out.size())
            out.resize(out.size() * 2);
        stream.next_out = reinterpret_cast<Bytef*>(out.data() + produced);
        stream.avail_out = static_cast<uInt>(out.size() - produced);
        rc = deflate(&stream, Z_FINISH);
        produced = static_cast<std::size_t>(stream.total_out);
    }
    deflateEnd(&stream);
    if (rc != Z_STREAM_END)
        return {};
    out.resize(produced);
    return out;
}

}  // namespace logi::flow::lib
