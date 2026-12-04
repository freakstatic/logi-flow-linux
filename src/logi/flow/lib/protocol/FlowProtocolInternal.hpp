#pragma once

#include "logi/flow/lib/protocol/FlowProtocol.hpp"
#include "logi/flow/lib/protocol/ProtocolContext.hpp"
#include "logi/flow/lib/protocol/WireReader.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>

namespace logi::flow::lib {

[[nodiscard]] Bytes settingsTableBodyWithIdentity(const ProtocolIdentity& identity, const DecodedSettings& settings);
[[nodiscard]] core::Result<HostRemovalSettings> hostRemovalBodiesWithIdentity(
    const ProtocolIdentity& identity, const DecodedSettings& current, const std::string& localHost,
    std::uint32_t localChannel, const std::string& targetHost, std::uint32_t targetChannel);

inline constexpr std::string_view kFallbackIdentityHex = "0006b0234c477493";
inline constexpr std::string_view kDefaultAllocator = "DefaultAllocator";
inline constexpr std::size_t kX25519KeySize = 32;
inline constexpr int kDeviceDataTailLength = 84;
inline constexpr std::uint32_t kUnsetChannel = 0xffffffffu;

// Read peer strings only after validating their length against the input and
// a caller-selected policy.
inline bool readBoundedString(const Bytes& data, std::size_t* cursor, std::size_t limit, std::string* value) {
    if (!cursor || !value || *cursor >= data.size() || *cursor > static_cast<std::size_t>(INT32_MAX))
        return false;
    int width = 0;
    const auto length = readEncodedSizeT(data, static_cast<int>(*cursor), &width);
    if (width <= 0 || length > limit || static_cast<std::size_t>(width) > data.size() - *cursor)
        return false;
    const auto start = *cursor + static_cast<std::size_t>(width);
    if (length > data.size() - start)
        return false;
    value->assign(data.data() + start, static_cast<std::size_t>(length));
    *cursor = start + static_cast<std::size_t>(length);
    return true;
}

inline unsigned char byteAt(std::string_view data, std::size_t offset) {
    return static_cast<unsigned char>(data[offset]);
}

/// Read a big-endian unsigned integer from a byte range at the given offset.
/// Returns std::nullopt on bounds failure.
template <typename T>
std::optional<T> readNetworkValue(const Bytes& data, int offset) noexcept {
    static_assert(std::is_unsigned_v<T> && sizeof(T) <= sizeof(std::uint64_t));
    if (offset < 0 || static_cast<std::size_t>(offset) > data.size() ||
        sizeof(T) > data.size() - static_cast<std::size_t>(offset))
        return std::nullopt;
    const auto base = static_cast<std::size_t>(offset);
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < sizeof(T); ++i)
        value = (value << 8) | static_cast<std::uint8_t>(static_cast<unsigned char>(data[base + i]));
    return static_cast<T>(value);
}

/// Read a pair of big-endian unsigned integers from a byte range.
template <typename T1, typename T2>
bool readNetworkPair(const Bytes& data, int offset, T1* first, T2* second) noexcept {
    if (!first || !second || offset < 0 || static_cast<std::size_t>(offset) > data.size() ||
        sizeof(T1) + sizeof(T2) > data.size() - static_cast<std::size_t>(offset)) {
        return false;
    }
    const auto a = readNetworkValue<T1>(data, offset);
    const auto b = readNetworkValue<T2>(data, offset + static_cast<int>(sizeof(T1)));
    if (!a || !b)
        return false;
    *first = *a;
    *second = *b;
    return true;
}

inline void append(Bytes* out, std::string_view value) {
    out->append(value.data(), value.size());
}

inline std::uint8_t u8(char c) {
    return static_cast<std::uint8_t>(c);
}

inline std::string lowerAscii(std::string s) {
    std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

inline bool startsWithAscii(std::string_view s, std::string_view p) {
    return s.starts_with(p);
}

inline bool endsWithAscii(std::string_view s, std::string_view p) {
    return s.ends_with(p);
}

void setFlowProtocolError(std::string* error, std::string message);

/// Extract a human-readable message from the currently-active exception.
[[nodiscard]] std::string currentExceptionMessage();

/// Capture the current exception message into \p error (if non-null) and
/// return false.  Uses \p fallback if the exception message is empty.
bool captureCurrentException(std::string* error, std::string_view fallback);

[[nodiscard]] Bytes deviceIdentity();
[[nodiscard]] ProtocolIdentity legacyProtocolIdentity();
[[nodiscard]] Bytes deviceConnectBodyWithIdentity(const ProtocolIdentity&, const char*, const std::string&,
                                                  std::uint32_t);
[[nodiscard]] std::optional<DeviceConnectInfo> deviceConnectWithIdentity(const ProtocolIdentity&, const Bytes&);
[[nodiscard]] Bytes deviceDataBodyWithIdentity(const ProtocolIdentity&, const Bytes&, std::uint32_t, const Bytes&);
[[nodiscard]] core::Result<Bytes> deviceInnerFrameWithIdentity(const ProtocolIdentity&, const Bytes&);
[[nodiscard]] Bytes settingsBodyWithIdentity(const ProtocolIdentity&, const SettingsPacket&);
[[nodiscard]] Bytes removalBodyWithIdentity(const ProtocolIdentity&, std::uint32_t, std::uint32_t, std::uint32_t);
[[nodiscard]] core::Result<DecodedSettings> settingsWithIdentity(const ProtocolIdentity&, const Bytes&);
[[nodiscard]] core::Result<std::uint32_t> settingsCounterWithIdentity(const ProtocolIdentity&, const Bytes&);
[[nodiscard]] Bytes discoveryBodyWithIdentity(const ProtocolIdentity&, DiscoveryKind, const std::string&, std::uint32_t,
                                              std::uint8_t, const Bytes&);
[[nodiscard]] bool replacePacketHostAndResize(Bytes* body, const std::string& hostName, std::string* error = nullptr);

}  // namespace logi::flow::lib
