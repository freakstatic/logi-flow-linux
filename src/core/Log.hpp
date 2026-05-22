
//
// Lightweight structured logging for the LogiOptionsLinux CLI / daemon.
//
// This header is intentionally header-only, dependency-free, and side-effect
// free.  It exposes:
//   - `log::Level`             – a small enum of severity levels
//   - `log::setLevel()`        – runtime threshold (default = Info)
//   - `log::log(level, fmt,…)` – format a single record on stderr
//   - `log::info()`, etc.      – convenience wrappers around `log()`
//
// Rationale:
//   The codebase historically uses a mix of `std::cerr`, `std::fprintf(stderr,…)`,
//   and ad-hoc "log to file" tail-ends.  Centralising this makes it possible to
//   filter by level and to silence the codebase in production without touching
//   every call site.

#pragma once

#include <cstdio>
#include <mutex>
#include <string_view>
#include <utility>

namespace logi::log {

enum class Level {
    Trace = 0,
    Debug = 1,
    Info = 2,
    Warn = 3,
    Error = 4,
    Off = 5,
};

// Compile-time minimum level.  Override with -DLOGI_FLOW_LOG_LEVEL=3 etc.
// Defaults to Info so release builds stay quiet while developers can turn on
// Debug/Trace with a single -D flag.
#ifndef LOGI_FLOW_LOG_LEVEL
#if defined(NDEBUG)
#define LOGI_FLOW_LOG_LEVEL 2  // Info
#else
#define LOGI_FLOW_LOG_LEVEL 1  // Debug
#endif
#endif

namespace detail {

inline Level& mutableLevel() {
    static Level level = Level{LOGI_FLOW_LOG_LEVEL};
    return level;
}

inline std::mutex& mutex() {
    static std::mutex m;
    return m;
}

inline std::string_view levelTag(Level l) noexcept {
    switch (l) {
        case Level::Trace:
            return "TRACE";
        case Level::Debug:
            return "DEBUG";
        case Level::Info:
            return "INFO";
        case Level::Warn:
            return "WARN";
        case Level::Error:
            return "ERROR";
        case Level::Off:
            return "OFF";
    }
    return "?";
}

template <typename... Args>
inline void emit(Level level, std::string_view tag, std::string_view fmt, Args&&... args) {
    if (level < mutableLevel())
        return;
    std::lock_guard<std::mutex> guard{mutex()};
    std::fputc('[', stderr);
    std::fwrite(tag.data(), 1, tag.size(), stderr);
    std::fputs("] ", stderr);
    std::fprintf(stderr, std::string{fmt}.c_str(), std::forward<Args>(args)...);
    std::fputc('\n', stderr);
}

}  // namespace detail

// Runtime threshold.  When the level argument is below this, the message is
// dropped.  Thread-safe; safe to call once at program start.
inline void setLevel(Level level) noexcept {
    detail::mutableLevel() = level;
}

inline Level level() noexcept {
    return detail::mutableLevel();
}

template <typename... Args>
inline void log(Level level, std::string_view fmt, Args&&... args) {
    if (level < detail::mutableLevel())
        return;
    detail::emit(level, detail::levelTag(level), fmt, std::forward<Args>(args)...);
}

template <typename... Args>
inline void trace(std::string_view fmt, Args&&... args) {
    log(Level::Trace, fmt, std::forward<Args>(args)...);
}

template <typename... Args>
inline void debug(std::string_view fmt, Args&&... args) {
    log(Level::Debug, fmt, std::forward<Args>(args)...);
}

template <typename... Args>
inline void info(std::string_view fmt, Args&&... args) {
    log(Level::Info, fmt, std::forward<Args>(args)...);
}

template <typename... Args>
inline void warn(std::string_view fmt, Args&&... args) {
    log(Level::Warn, fmt, std::forward<Args>(args)...);
}

template <typename... Args>
inline void error(std::string_view fmt, Args&&... args) {
    log(Level::Error, fmt, std::forward<Args>(args)...);
}

}  // namespace logi::log
