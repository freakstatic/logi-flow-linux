#pragma once

#include "flow/MarconiCrypto.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cctype>
#include <cstdlib>
#include <cstdint>
#include <iomanip>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#include <unistd.h>

namespace logi::flow::cli {

using Args = std::vector<std::string>;
using Clock = std::chrono::steady_clock;

inline std::uint8_t u8(char c) { return static_cast<std::uint8_t>(c); }
inline Bytes left(const Bytes &b, std::size_t n) { return b.substr(0, std::min(n, b.size())); }

inline std::string trim(std::string s)
{
    auto notSpace = [](unsigned char c) { return !std::isspace(c); };
    s.erase(s.begin(), std::find_if(s.begin(), s.end(), notSpace));
    s.erase(std::find_if(s.rbegin(), s.rend(), notSpace).base(), s.end());
    return s;
}

inline std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c){ return static_cast<char>(std::tolower(c)); });
    return s;
}

inline std::string systemHostName()
{
    char buf[256] = {};
    if (gethostname(buf, sizeof(buf) - 1) == 0 && buf[0]) {
        std::string name = trim(buf);
        const auto dot = name.find('.');
        if (dot != std::string::npos) name.resize(dot);
        if (!name.empty()) return name;
    }
    return "linux-host";
}

inline bool startsWith(std::string_view s, std::string_view p) { return s.size() >= p.size() && s.substr(0, p.size()) == p; }
inline bool containsCi(std::string_view hay, std::string_view needle) { return lower(std::string(hay)).find(lower(std::string(needle))) != std::string::npos; }

inline std::vector<std::string> splitWhitespace(const std::string &s)
{
    std::istringstream iss(s);
    std::vector<std::string> out;
    std::string tok;
    while (iss >> tok) out.push_back(tok);
    return out;
}

inline std::string argValue(const Args &args, const std::string &name)
{
    const std::string prefix = name + "=";
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (args[i] == name && i + 1 < args.size()) return args[i + 1];
        if (startsWith(args[i], prefix)) return args[i].substr(prefix.size());
    }
    return {};
}

inline bool hasArg(const Args &args, const std::string &name)
{
    return std::find(args.begin(), args.end(), name) != args.end();
}

inline void removeAll(Args *args, const std::string &name)
{
    if (!args) return;
    args->erase(std::remove(args->begin(), args->end(), name), args->end());
}

inline std::string flowChannelValue(const Args &args) { return argValue(args, "--flow-channel"); }

inline std::optional<int> parseInt(const std::string &s)
{
    if (s.empty()) return std::nullopt;
    char *end = nullptr;
    errno = 0;
    long v = std::strtol(s.c_str(), &end, 10);
    if (errno || !end || *end != '\0' || v < std::numeric_limits<int>::min() || v > std::numeric_limits<int>::max()) return std::nullopt;
    return static_cast<int>(v);
}

inline std::optional<double> parseDouble(const std::string &s)
{
    if (s.empty()) return std::nullopt;
    char *end = nullptr;
    errno = 0;
    double v = std::strtod(s.c_str(), &end);
    if (errno || !end || *end != '\0') return std::nullopt;
    return v;
}

inline std::string fmtFloat(double value, int precision = 3)
{
    std::ostringstream ss;
    ss << std::fixed << std::setprecision(precision) << value;
    return ss.str();
}

inline std::string hex4(std::uint16_t v)
{
    std::ostringstream ss;
    ss << std::hex << std::setw(4) << std::setfill('0') << v;
    return ss.str();
}

inline std::int64_t elapsedMs(Clock::time_point start)
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
}

inline void sleepMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

inline bool parseDirectionValue(const std::string &value, std::uint32_t *direction)
{
    if (!direction) return false;
    const std::string v = lower(trim(value));
    if (v == "0" || v == "reverse" || v == "left" || v == "back") { *direction = 0; return true; }
    if (v == "1" || v == "forward" || v == "right") { *direction = 1; return true; }
    return false;
}

inline std::string tokenValue(const Args &tokens, const std::string &name)
{
    const std::string prefix = name + "=";
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        if (tokens[i] == name && i + 1 < tokens.size()) return tokens[i + 1];
        if (startsWith(tokens[i], prefix)) return tokens[i].substr(prefix.size());
    }
    return {};
}

inline bool isHexString(const std::string &value)
{
    if (value.empty() || (value.size() % 2) != 0) return false;
    return std::all_of(value.begin(), value.end(), [](unsigned char c){ return std::isxdigit(c); });
}

} // namespace logi::flow::cli
