#pragma once

#include "logi/flow/lib/FlowProtocol.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace logi::flow::lib {

inline constexpr std::string_view kFallbackIdentityHex = "0006b0234c477493";
inline constexpr std::string_view kDefaultAllocator = "DefaultAllocator";
inline constexpr std::size_t kX25519KeySize = 32;
inline constexpr int kDeviceDataTailLength = 84;
inline constexpr std::uint32_t kUnsetChannel = 0xffffffffu;
inline constexpr std::uint16_t kLogitechVendorId = 0x046d;

inline unsigned char byteAt(std::string_view data, std::size_t offset) {
    return static_cast<unsigned char>(data[offset]);
}

inline void append(Bytes* out, std::string_view value) {
    out->append(value.data(), value.size());
}

inline std::uint8_t u8(char c) {
    return static_cast<std::uint8_t>(c);
}

inline std::string lowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

inline bool startsWithAscii(std::string_view s, std::string_view p) {
    return s.size() >= p.size() && s.substr(0, p.size()) == p;
}

inline bool endsWithAscii(std::string_view s, std::string_view p) {
    return s.size() >= p.size() && s.substr(s.size() - p.size()) == p;
}

void setFlowProtocolError(std::string* error, std::string message);
[[nodiscard]] std::optional<std::uint16_t> parseHexU16(std::string_view value);
[[nodiscard]] Bytes readHidUniqFromSysfs();
[[nodiscard]] Bytes deviceIdentity();
[[nodiscard]] Bytes makeFarsPacket(std::string_view packetClass, std::uint16_t version, const Bytes& payload);
[[nodiscard]] bool readLengthPrefixedString(const Bytes& data, int offset, std::string* value);
[[nodiscard]] bool replacePacketHostAndResize(Bytes* body, const std::string& hostName, std::string* error = nullptr);

}  // namespace logi::flow::lib
