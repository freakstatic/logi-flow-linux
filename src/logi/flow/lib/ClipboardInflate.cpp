// SPDX-License-Identifier: GPL-2.0-or-later

#include "logi/flow/lib/ClipboardInflate.hpp"

#include <algorithm>
#include <cstring>
#include <zlib.h>

namespace logi::flow::lib {

namespace {

// Maximum decompressed clipboard size (16 MB).  Prevents decompression-bomb
// attacks where a malicious peer sends a tiny zlib payload that decompresses
// to gigabytes, causing OOM.
constexpr std::size_t kMaxInflatedSize = 16 * 1024 * 1024;

}  // namespace

Bytes inflateClipboardPayload(const Bytes& data) {
    if (data.size() < 8)
        return {};
    if (static_cast<unsigned char>(data[0]) != 0x78)
        return {};
    const auto secondByte = static_cast<unsigned char>(data[1]);
    if (secondByte != 0x9c && secondByte != 0xda && secondByte != 0x01 && secondByte != 0x5e)
        return {};

    // zlib's z_stream expects a mutable Bytef* input pointer even though it
    // does not modify the source data.  Copy the compressed payload into a
    // mutable buffer so we can avoid const_cast.
    Bytes compressed(data.begin() + 2, data.end() - 4);
    z_stream stream{};
    stream.next_in = reinterpret_cast<Bytef*>(compressed.data());
    stream.avail_in = static_cast<uInt>(compressed.size());
    if (inflateInit(&stream) != Z_OK)
        return {};

    Bytes out;
    out.resize((data.size() * 4) + 64);
    std::size_t produced = 0;
    int rc = Z_OK;
    while (rc == Z_OK) {
        if (produced == out.size()) {
            if (out.size() >= kMaxInflatedSize)
                return {};
            out.resize(std::min(out.size() * 2, kMaxInflatedSize));
        }
        stream.next_out = reinterpret_cast<Bytef*>(out.data() + produced);
        stream.avail_out = static_cast<uInt>(out.size() - produced);
        rc = inflate(&stream, Z_FINISH);
        produced = static_cast<std::size_t>(stream.total_out);
    }
    inflateEnd(&stream);
    if (rc != Z_STREAM_END) {
        // Fall back to wbits=-15 raw inflate in case the trailer bytes are
        // missing or the stream uses a non-standard layout.
        Bytes compressed2(data.begin() + 2, data.end());
        z_stream stream2{};
        stream2.next_in = reinterpret_cast<Bytef*>(compressed2.data());
        stream2.avail_in = static_cast<uInt>(compressed2.size());
        if (inflateInit2(&stream2, -15) != Z_OK)
            return {};
        Bytes out2;
        out2.resize((data.size() * 4) + 64);
        std::size_t produced2 = 0;
        int rc2 = Z_OK;
        while (rc2 == Z_OK) {
            if (produced2 == out2.size()) {
                if (out2.size() >= kMaxInflatedSize)
                    return {};
                out2.resize(std::min(out2.size() * 2, kMaxInflatedSize));
            }
            stream2.next_out = reinterpret_cast<Bytef*>(out2.data() + produced2);
            stream2.avail_out = static_cast<uInt>(out2.size() - produced2);
            rc2 = inflate(&stream2, Z_FINISH);
            produced2 = static_cast<std::size_t>(stream2.total_out);
        }
        inflateEnd(&stream2);
        if (rc2 != Z_STREAM_END)
            return {};
        out2.resize(produced2);
        return out2;
    }
    out.resize(produced);
    return out;
}

Bytes deflateClipboardPayload(const Bytes& data) {
    if (data.empty())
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