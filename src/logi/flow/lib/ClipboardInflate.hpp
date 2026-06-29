// SPDX-License-Identifier: GPL-2.0-or-later
//
// ClipboardInflate.hpp — zlib decompression helper for clipboard payloads.
//
// Windows Logi Options+ FormatDataPacket text payloads are zlib-compressed
// (with the standard 78 9c / 78 da header and 4-byte Adler32 trailer).
// Use inflateClipboardPayload() to inflate them back to the original
// UTF-8 text.  Returns an empty Bytes if the input doesn't look like
// zlib or decompression fails.

#pragma once

#include "logi/flow/lib/FlowProtocol.hpp"

namespace logi::flow::lib {

/// Inflate a zlib-compressed clipboard payload.
/// Returns empty Bytes if the input is not zlib or decompression fails.
/// Caps output at 16 MB to prevent decompression-bomb attacks.
[[nodiscard]] Bytes inflateClipboardPayload(const Bytes& data);

/// Deflate (zlib-compress) a clipboard payload for sending to the
/// Windows peer, which expects text/* FormatDataPacket payloads to
/// be zlib-compressed (78 9c header + Adler32 trailer).
/// Returns empty Bytes on compression failure.
[[nodiscard]] Bytes deflateClipboardPayload(const Bytes& data);

}  // namespace logi::flow::lib