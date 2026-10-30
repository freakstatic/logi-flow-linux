#pragma once

#include "logi/flow/cli/CliTypes.hpp"
#include "logi/flow/lib/FlowProtocol.hpp"

#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace logi::flow::cli {

using logi::flow::lib::bytesToHex;
using logi::flow::lib::hexToBytes;
using logi::flow::lib::kBeaconPad;
using logi::flow::lib::kBeaconTailBroadcast;
using logi::flow::lib::kBeaconTailDirected;
using logi::flow::lib::kBootstrapKeyHex;
using logi::flow::lib::kBootstrapKeyIdHex;
using logi::flow::lib::kDiscoveryPad;
using logi::flow::lib::kDiscoveryReplyBroadcastBeaconPad;
using logi::flow::lib::kDiscoveryReplyBroadcastPingPad;
using logi::flow::lib::kDiscoveryReplyDirectedBeaconPad;
using logi::flow::lib::kDiscoveryReplyDirectedPingPad;
using logi::flow::lib::kDiscoveryReplyPeerBeaconPad;
using logi::flow::lib::kDiscoveryReplyPeerDiscoveryPad;
using logi::flow::lib::kPingPad;

inline std::uint8_t u8(char c) noexcept {
    return static_cast<std::uint8_t>(c);
}
inline Bytes left(const Bytes& b, std::size_t n) {
    return b.substr(0, std::min(n, b.size()));
}

inline std::string trim(std::string s) {
    auto notSpace = [](unsigned char c) { return !std::isspace(c); };
    s.erase(s.begin(), std::find_if(s.begin(), s.end(), notSpace));
    s.erase(std::find_if(s.rbegin(), s.rend(), notSpace).base(), s.end());
    return s;
}

inline std::string lower(std::string s) {
    std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

[[nodiscard]] inline std::string systemHostName() {
    std::array<char, 256> buf{};
    if (gethostname(buf.data(), buf.size() - 1) == 0 && buf[0]) {
        std::string name = trim(buf.data());
        const auto dot = name.find('.');
        if (dot != std::string::npos)
            name.resize(dot);
        if (!name.empty())
            return name;
    }
    return "linux-host";
}

[[nodiscard]] inline bool startsWith(std::string_view s, std::string_view p) {
    return s.starts_with(p);
}
[[nodiscard]] inline bool containsCi(std::string_view hay, std::string_view needle) {
    return lower(std::string(hay)).find(lower(std::string(needle))) != std::string::npos;
}

[[nodiscard]] inline std::vector<std::string> splitWhitespace(const std::string& s) {
    std::istringstream iss(s);
    std::vector<std::string> out;
    std::string tok;
    while (iss >> tok)
        out.push_back(tok);
    return out;
}

[[nodiscard]] inline std::string argValue(const Args& args, const std::string& name) {
    const std::string prefix = name + "=";
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (args[i] == name && i + 1 < args.size())
            return args[i + 1];
        if (startsWith(args[i], prefix))
            return args[i].substr(prefix.size());
    }
    return {};
}

[[nodiscard]] inline bool hasArg(const Args& args, const std::string& name) {
    return std::ranges::find(args, name) != args.end();
}

inline void removeAll(Args* args, const std::string& name) {
    if (!args)
        return;
    std::erase(*args, name);
}

[[nodiscard]] inline std::string flowChannelValue(const Args& args) {
    return argValue(args, "--flow-channel");
}

[[nodiscard]] inline std::optional<int> parseInt(const std::string& s) {
    if (s.empty())
        return std::nullopt;
    int value = 0;
    const auto* first = s.data();
    const auto* last = s.data() + s.size();
    const auto result = std::from_chars(first, last, value, 10);
    if (result.ec != std::errc{} || result.ptr != last)
        return std::nullopt;
    return value;
}

[[nodiscard]] inline std::optional<double> parseDouble(const std::string& s) {
    if (s.empty())
        return std::nullopt;
    // Preserve the established strtod grammar (leading whitespace/+ and hex
    // floats), locale and ERANGE behavior. from_chars is not a drop-in here.
    char* end = nullptr;
    errno = 0;
    const double v = std::strtod(s.c_str(), &end);
    if (errno != 0 || end == s.c_str() || end != s.data() + s.size() || !std::isfinite(v))
        return std::nullopt;
    return v;
}

[[nodiscard]] inline std::optional<std::uint32_t> parseUint32(std::string_view text) {
    if (text.empty())
        return std::nullopt;
    std::uint32_t value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size())
        return std::nullopt;
    return value;
}

inline std::string fmtFloat(double value, int precision = 3) {
    std::ostringstream ss;
    ss << std::fixed << std::setprecision(precision) << value;
    return ss.str();
}

inline std::string hex4(std::uint16_t v) {
    std::ostringstream ss;
    ss << std::hex << std::setw(4) << std::setfill('0') << v;
    return ss.str();
}

[[nodiscard]] inline std::int64_t elapsedMs(Clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
}

inline void sleepMs(int ms) {
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

inline bool parseDirectionValue(const std::string& value, std::uint32_t* direction) {
    if (!direction)
        return false;
    const std::string v = lower(trim(value));
    if (v == "0" || v == "reverse" || v == "left" || v == "back") {
        *direction = 0;
        return true;
    }
    if (v == "1" || v == "forward" || v == "right") {
        *direction = 1;
        return true;
    }
    return false;
}

[[nodiscard]] inline std::string tokenValue(const Args& tokens, const std::string& name) {
    const std::string prefix = name + "=";
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        if (tokens[i] == name && i + 1 < tokens.size())
            return tokens[i + 1];
        if (startsWith(tokens[i], prefix))
            return tokens[i].substr(prefix.size());
    }
    return {};
}

[[nodiscard]] inline bool isHexString(const std::string& value) {
    if (value.empty() || (value.size() % 2) != 0)
        return false;
    return std::ranges::all_of(value, [](unsigned char c) { return std::isxdigit(c); });
}

}  // namespace logi::flow::cli
