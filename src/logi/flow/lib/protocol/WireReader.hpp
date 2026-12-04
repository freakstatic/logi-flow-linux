// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "core/Result.hpp"

#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace logi::flow::lib {

inline constexpr std::size_t kMarconiKeyIdSize = 32;
inline constexpr std::size_t kFrameHeaderSize = kMarconiKeyIdSize + 4;
inline constexpr std::size_t kCiphertextHeaderSize = 8;
inline constexpr std::size_t kPlaintextHeaderSize = 2;
inline constexpr int kPlaintextMaxRandomLength = 100;
inline constexpr std::uint8_t kPlaintextFlagSessionHeader = 1;
inline constexpr std::size_t kSessionGuidSize = 16;
inline constexpr std::size_t kSessionHeaderSize = kSessionGuidSize + 8;

// Prefix-varint width matching thekogans::util::SizeT wire encoding (1..9 bytes).
[[nodiscard]] constexpr std::size_t encodedSizeTWidth(std::uint64_t value) noexcept {
    return static_cast<std::size_t>((63 - std::countl_zero(value | std::uint64_t{1})) / 7 + 1);
}

[[nodiscard]] constexpr std::size_t decodedSizeTWidth(std::uint8_t firstByte) noexcept {
    return static_cast<std::size_t>(std::countr_zero(static_cast<unsigned>(firstByte) | 0x100u) + 1);
}

// Exception-free big-endian wire writer matching the Logitech Flow / Marconi
// binary format (network byte order + prefix-varint SizeT).
class WireWriter {
public:
    explicit WireWriter(std::size_t reserveBytes = 0) {
        if (reserveBytes > 0)
            _buffer.reserve(reserveBytes);
    }

    void reserve(std::size_t capacity) { _buffer.reserve(capacity); }
    [[nodiscard]] std::size_t size() const noexcept { return _buffer.size(); }

    void byte(std::uint8_t value) { _buffer.push_back(static_cast<char>(value)); }

    void be16(std::uint16_t value) {
        byte(static_cast<std::uint8_t>((value >> 8) & 0xffu));
        byte(static_cast<std::uint8_t>(value & 0xffu));
    }

    void be32(std::uint32_t value) {
        byte(static_cast<std::uint8_t>((value >> 24) & 0xffu));
        byte(static_cast<std::uint8_t>((value >> 16) & 0xffu));
        byte(static_cast<std::uint8_t>((value >> 8) & 0xffu));
        byte(static_cast<std::uint8_t>(value & 0xffu));
    }

    void be64(std::uint64_t value) {
        for (int shift = 56; shift >= 0; shift -= 8)
            byte(static_cast<std::uint8_t>((value >> shift) & 0xffu));
    }

    void raw(std::string_view bytes) {
        if (!bytes.empty())
            _buffer.append(bytes.data(), bytes.size());
    }

    void raw(std::span<const std::uint8_t> bytes) {
        if (!bytes.empty())
            _buffer.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    }

    void zeros(std::size_t count) {
        if (count > 0)
            _buffer.append(count, '\0');
    }

    // Encodes a prefix-varint matching thekogans::util::SizeT wire format.
    void sizeT(std::uint64_t value) {
        const std::size_t width = encodedSizeTWidth(value);
        if (width < 9) {
            std::uint64_t encoded = ((value << 1) | std::uint64_t{1}) << (width - 1);
            for (std::size_t i = 0; i < width; ++i) {
                byte(static_cast<std::uint8_t>(encoded & 0xffu));
                encoded >>= 8;
            }
        } else {
            byte(0);
            be64(value);
        }
    }

    void string(std::string_view value) {
        sizeT(value.size());
        raw(value);
    }

    [[nodiscard]] std::string take() && noexcept { return std::move(_buffer); }
    [[nodiscard]] const std::string& bytes() const noexcept { return _buffer; }

private:
    std::string _buffer;
};

// Exception-free, bounds-checked wire cursor over a non-owning byte span.
// Records the first protocol error and turns subsequent reads into safe no-ops
// so packet parsers stay linear without exception-driven control flow.
class WireCursor {
public:
    explicit WireCursor(std::span<const std::byte> bytes) noexcept : _bytes(bytes) {}
    explicit WireCursor(std::string_view text) noexcept
        : _bytes(std::as_bytes(std::span<const char>{text.data(), text.size()})) {}

    [[nodiscard]] std::size_t remaining() const noexcept { return _bytes.size() - _pos; }
    [[nodiscard]] std::size_t position() const noexcept { return _pos; }
    [[nodiscard]] bool ok() const noexcept { return !_error.has_value(); }
    [[nodiscard]] const std::optional<core::Error>& error() const noexcept { return _error; }

    void fail(std::string_view message, core::ErrorCode code = core::ErrorCode::Protocol) {
        if (!_error)
            _error.emplace(code, std::string(message));
    }

    bool check(bool condition, std::string_view message, core::ErrorCode code = core::ErrorCode::Protocol) {
        if (!condition)
            fail(message, code);
        return ok();
    }

    [[nodiscard]] std::string_view take(std::uint64_t count, std::string_view errorMessage = "wire field truncated") {
        if (!ok())
            return {};
        if (count > remaining()) {
            fail(errorMessage);
            return {};
        }
        const auto length = static_cast<std::size_t>(count);
        const std::string_view slice(reinterpret_cast<const char*>(_bytes.data() + _pos), length);
        _pos += length;
        return slice;
    }

    [[nodiscard]] std::uint8_t byte(std::string_view errorMessage = "wire field truncated") {
        const auto slice = take(1, errorMessage);
        return slice.empty() ? 0 : static_cast<std::uint8_t>(static_cast<unsigned char>(slice[0]));
    }

    [[nodiscard]] std::uint64_t be(unsigned width, std::string_view errorMessage = "wire integer truncated") {
        std::uint64_t value = 0;
        for (unsigned i = 0; i < width; ++i)
            value = (value << 8) | byte(errorMessage);
        return value;
    }

    // Decodes the prefix-varint SizeT unsigned integer without allocating or throwing.
    [[nodiscard]] std::uint64_t sizeT(std::string_view errorMessage = "wire SizeT truncated") {
        const auto first = byte(errorMessage);
        if (!ok())
            return 0;
        const std::size_t width = decodedSizeTWidth(first);
        if (width == 9)
            return be(8, errorMessage);
        std::uint64_t value = first;
        for (std::size_t i = 1; i < width; ++i)
            value |= static_cast<std::uint64_t>(byte(errorMessage)) << (i * 8);
        return value >> width;
    }

    [[nodiscard]] std::string_view stringView(std::size_t limit,
                                              std::string_view limitMessage = "wire string exceeds limit",
                                              std::string_view truncMessage = "wire field truncated") {
        const auto length = sizeT(truncMessage);
        if (!check(length <= limit, limitMessage))
            return {};
        return take(length, truncMessage);
    }

    [[nodiscard]] std::string string(std::size_t limit, std::string_view limitMessage = "wire string exceeds limit",
                                     std::string_view truncMessage = "wire field truncated") {
        return std::string(stringView(limit, limitMessage, truncMessage));
    }

    [[nodiscard]] bool boolean(std::string_view invalidMessage = "wire bool invalid") {
        const auto value = byte();
        if (!check(value <= 1, invalidMessage))
            return false;
        return value != 0;
    }

    bool requireEnd(std::string_view message = "trailing payload bytes") { return check(remaining() == 0, message); }

    template <typename T>
    [[nodiscard]] core::Result<T> finish(T&& value) const {
        if (_error)
            return *_error;
        return std::forward<T>(value);
    }

private:
    std::span<const std::byte> _bytes;
    std::size_t _pos = 0;
    std::optional<core::Error> _error;
};

}  // namespace logi::flow::lib
