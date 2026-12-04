// SPDX-License-Identifier: GPL-2.0-or-later

#include "logi/flow/lib/protocol/ClipboardInflate.hpp"

#include <array>
#include <limits>
#include <zlib.h>

namespace logi::flow::lib {

namespace {

// Keep decompressed payloads under the same bound as clipboard text transfers.
constexpr std::size_t kMaxInflatedSize = kMaxClipboardTextSize;

std::optional<Bytes> inflateWithWindow(const Bytes& input, std::size_t maxOutputBytes) {
    if (input.empty() || input.size() > std::numeric_limits<uInt>::max())
        return std::nullopt;

    z_stream stream{};
    if (inflateInit(&stream) != Z_OK)
        return std::nullopt;
    struct Cleanup {
        z_stream* stream;
        ~Cleanup() { inflateEnd(stream); }
    } cleanup{&stream};

    stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(input.data()));
    stream.avail_in = static_cast<uInt>(input.size());
    Bytes output;
    std::array<char, std::size_t{64} * 1024> chunk{};
    int rc = Z_OK;
    while (rc == Z_OK) {
        stream.next_out = reinterpret_cast<Bytef*>(chunk.data());
        stream.avail_out = static_cast<uInt>(chunk.size());
        rc = inflate(&stream, Z_NO_FLUSH);
        const std::size_t produced = chunk.size() - stream.avail_out;
        if (produced > maxOutputBytes - output.size()) {
            return std::nullopt;
        }
        output.append(chunk.data(), produced);
        if (rc == Z_OK && produced == 0 && stream.avail_in == 0) {
            rc = Z_DATA_ERROR;
            break;
        }
    }
    // Exactly one complete zlib stream: no raw fallback, suffix or concatenation.
    if (rc != Z_STREAM_END || stream.avail_in != 0)
        return std::nullopt;
    return output;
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
    return inflateWithWindow(data, maxOutputBytes);
}

Bytes deflateClipboardPayload(const Bytes& data) {
    if (data.size() > std::numeric_limits<uInt>::max())
        return {};

    z_stream stream{};
    // deflateInit emits a zlib wrapper, including for empty data.
    if (deflateInit(&stream, Z_DEFAULT_COMPRESSION) != Z_OK)
        return {};
    struct Cleanup {
        z_stream* stream;
        ~Cleanup() { deflateEnd(stream); }
    } cleanup{&stream};

    stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(data.data()));
    stream.avail_in = static_cast<uInt>(data.size());

    Bytes out;
    const auto bound = static_cast<std::size_t>(deflateBound(&stream, static_cast<uLong>(data.size())));
    out.resize(std::max<std::size_t>(bound, 64));
    std::size_t produced = 0;
    int rc = Z_OK;
    constexpr std::size_t kMaxChunk = std::numeric_limits<uInt>::max();
    while (rc == Z_OK) {
        if (produced == out.size())
            out.resize(out.size() + std::max<std::size_t>(out.size() / 2, 64));
        const std::size_t available = std::min(out.size() - produced, kMaxChunk);
        stream.next_out = reinterpret_cast<Bytef*>(out.data() + produced);
        stream.avail_out = static_cast<uInt>(available);
        rc = deflate(&stream, Z_FINISH);
        produced += available - stream.avail_out;
    }
    if (rc != Z_STREAM_END)
        return {};
    out.resize(produced);
    return out;
}

}  // namespace logi::flow::lib
