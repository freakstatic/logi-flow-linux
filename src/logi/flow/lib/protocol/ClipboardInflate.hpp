// SPDX-License-Identifier: GPL-2.0-or-later
//
// ClipboardInflate.hpp — zlib decompression helper for clipboard payloads.
//
// All native FormatDataPacket and FileDataPacket payloads are zlib-compressed,
// independently of format. Only a complete, single zlib stream is accepted.

#pragma once

#include "logi/flow/lib/protocol/FlowProtocol.hpp"

#include <cstddef>
#include <optional>

namespace logi::flow::lib {

/// Inflate a zlib-compressed clipboard payload.
/// Returns empty Bytes if the input is not zlib or decompression fails.
/// Caps output at 64 MiB to prevent decompression-bomb attacks.
[[nodiscard]] Bytes inflateClipboardPayload(const Bytes& data);

/// Inflate a zlib-compressed payload with a caller-provided output limit.
/// Returns empty Bytes when the input is not zlib, decompression fails, or
/// the expanded data exceeds maxOutputBytes.
[[nodiscard]] Bytes inflateClipboardPayload(const Bytes& data, std::size_t maxOutputBytes);

/// Checked form of inflateClipboardPayload(). Unlike the legacy helpers,
/// distinguishes a valid empty stream from an invalid or over-limit stream.
/// Rejects trailing bytes, concatenated streams, raw DEFLATE and invalid checksums.
[[nodiscard]] std::optional<Bytes> inflateClipboardPayloadChecked(const Bytes& data, std::size_t maxOutputBytes);

/// Deflate (zlib-compress) a clipboard payload for sending to the
/// Windows peer. Empty input produces a valid compressed empty stream.
/// Returns empty Bytes on compression failure.
[[nodiscard]] Bytes deflateClipboardPayload(const Bytes& data);

}  // namespace logi::flow::lib
