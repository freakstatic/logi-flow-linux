#pragma once

#include "logi/flow/lib/FlowProtocol.hpp"
#include "thekogans/util/Buffer.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace logi::flow::lib {

namespace tutil = thekogans::util;

inline constexpr std::string_view kFallbackIdentityHex = "0006b0234c477493";
inline constexpr std::string_view kDefaultAllocator = "DefaultAllocator";
inline constexpr std::size_t kX25519KeySize = 32;
inline constexpr int kDeviceDataTailLength = 84;
inline constexpr std::uint32_t kUnsetChannel = 0xffffffffu;

// Read peer strings only after validating their length against the input and
// a caller-selected policy. Upstream string extraction allocates first.
inline bool readBoundedString(const Bytes& data, std::size_t* cursor, std::size_t limit, std::string* value) {
    if (!cursor || !value || *cursor >= data.size() || *cursor > std::size_t(INT32_MAX))
        return false;
    int width = 0;
    const auto length = readEncodedSizeT(data, static_cast<int>(*cursor), &width);
    if (width <= 0 || length > limit || std::size_t(width) > data.size() - *cursor)
        return false;
    const auto start = *cursor + std::size_t(width);
    if (length > data.size() - start)
        return false;
    value->assign(data.data() + start, static_cast<std::size_t>(length));
    *cursor = start + static_cast<std::size_t>(length);
    return true;
}

inline unsigned char byteAt(std::string_view data, std::size_t offset) {
    return static_cast<unsigned char>(data[offset]);
}

/// Extract a Bytes range from a thekogans Buffer's read pointer.
/// Shared across all protocol TUs to avoid duplication.
inline Bytes bytesFromBuffer(const tutil::Buffer& buffer) {
    return {reinterpret_cast<const char*>(buffer.GetReadPtr()), buffer.GetDataAvailableForReading()};
}

/// Read a big-endian network value from a byte range at the given offset.
/// Returns std::nullopt on bounds or parse failure.
template <typename T>
std::optional<T> readNetworkValue(const Bytes& data, int offset) noexcept {
    if (offset < 0 || offset + static_cast<int>(sizeof(T)) > static_cast<int>(data.size()))
        return std::nullopt;
    try {
        tutil::TenantReadBuffer reader(tutil::NetworkEndian,
                                       const_cast<char*>(data.data() + static_cast<std::size_t>(offset)), sizeof(T));
        T value{};
        reader >> value;
        return value;
    } catch (...) {
        return std::nullopt;
    }
}

/// Read a pair of big-endian network values from a byte range.
template <typename T1, typename T2>
bool readNetworkPair(const Bytes& data, int offset, T1* first, T2* second) noexcept {
    if (!first || !second || offset < 0 ||
        offset + static_cast<int>(sizeof(T1) + sizeof(T2)) > static_cast<int>(data.size())) {
        return false;
    }
    try {
        tutil::TenantReadBuffer reader(tutil::NetworkEndian,
                                       const_cast<char*>(data.data() + static_cast<std::size_t>(offset)),
                                       sizeof(T1) + sizeof(T2));
        reader >> *first >> *second;
        return true;
    } catch (...) {
        return false;
    }
}

inline void append(Bytes* out, std::string_view value) {
    out->append(value.data(), value.size());
}

inline std::uint8_t u8(char c) {
    return static_cast<std::uint8_t>(c);
}

inline std::string lowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

inline bool startsWithAscii(std::string_view s, std::string_view p) {
    return s.size() >= p.size() && s.substr(0, p.size()) == p;
}

inline bool endsWithAscii(std::string_view s, std::string_view p) {
    return s.size() >= p.size() && s.substr(s.size() - p.size()) == p;
}

void setFlowProtocolError(std::string* error, std::string message);

/// Extract a human-readable message from the currently-active exception.
/// Handles thekogans::util::Exception, std::exception, and unknown exceptions.
[[nodiscard]] std::string currentExceptionMessage();

/// Capture the current exception message into \p error (if non-null) and
/// return false.  Uses \p fallback if the exception message is empty.
bool captureCurrentException(std::string* error, std::string_view fallback);

[[nodiscard]] Bytes deviceIdentity();
[[nodiscard]] Bytes makeFarsPacket(std::string_view packetClass, std::uint16_t version, const Bytes& payload);
[[nodiscard]] bool replacePacketHostAndResize(Bytes* body, const std::string& hostName, std::string* error = nullptr);

}  // namespace logi::flow::lib
