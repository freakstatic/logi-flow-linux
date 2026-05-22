#pragma once

#include "core/Result.hpp"
#include "logi/flow/lib/MarconiCrypto.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace logi::flow::lib {

struct EncodedSize {
    std::uint64_t value = 0;
    int length = 0;
};

class PacketReader {
public:
    explicit PacketReader(std::string_view bytes) : bytes_{bytes} {}
    explicit PacketReader(const Bytes& bytes) : bytes_{bytes} {}

    [[nodiscard]] std::size_t position() const noexcept { return cursor_; }
    [[nodiscard]] std::size_t remaining() const noexcept { return bytes_.size() - cursor_; }

    [[nodiscard]] bool startsWith(std::string_view prefix) const noexcept {
        return remaining() >= prefix.size() && bytes_.substr(cursor_, prefix.size()) == prefix;
    }

    [[nodiscard]] bool skip(std::size_t length) noexcept {
        if (length > remaining())
            return false;
        cursor_ += length;
        return true;
    }

    [[nodiscard]] core::Result<std::uint8_t> readU8() {
        if (remaining() == 0)
            return core::Error(core::ErrorCode::OutOfRange, "packet reader byte missing");
        return static_cast<std::uint8_t>(static_cast<unsigned char>(bytes_[cursor_++]));
    }

    [[nodiscard]] core::Result<std::uint32_t> readU32Be() {
        if (remaining() < 4)
            return core::Error(core::ErrorCode::OutOfRange, "packet reader u32 missing");
        const auto value = (std::uint32_t(static_cast<unsigned char>(bytes_[cursor_])) << 24) |
                           (std::uint32_t(static_cast<unsigned char>(bytes_[cursor_ + 1])) << 16) |
                           (std::uint32_t(static_cast<unsigned char>(bytes_[cursor_ + 2])) << 8) |
                           std::uint32_t(static_cast<unsigned char>(bytes_[cursor_ + 3]));
        cursor_ += 4;
        return value;
    }

    [[nodiscard]] core::Result<std::string_view> readBytes(std::size_t length) {
        if (length > remaining())
            return core::Error(core::ErrorCode::OutOfRange, "packet reader read past end");
        const auto start = cursor_;
        cursor_ += length;
        return bytes_.substr(start, length);
    }

    [[nodiscard]] core::Result<EncodedSize> readEncodedSize() {
        if (remaining() == 0)
            return core::Error(core::ErrorCode::OutOfRange, "encoded size missing");

        std::uint16_t first = static_cast<unsigned char>(bytes_[cursor_]) | 0x100;
        int trailing = 0;
        while ((first & 1) == 0) {
            ++trailing;
            first >>= 1;
        }

        const int length = trailing + 1;
        if (static_cast<std::size_t>(length) > remaining())
            return core::Error(core::ErrorCode::OutOfRange, "encoded size truncated");

        std::uint64_t encoded = 0;
        for (int i = 0; i < length; ++i) {
            encoded |= std::uint64_t(static_cast<unsigned char>(bytes_[cursor_ + static_cast<std::size_t>(i)]))
                       << (i * 8);
        }
        cursor_ += static_cast<std::size_t>(length);
        return EncodedSize{encoded >> length, length};
    }

private:
    std::string_view bytes_;
    std::size_t cursor_ = 0;
};

}  // namespace logi::flow::lib
