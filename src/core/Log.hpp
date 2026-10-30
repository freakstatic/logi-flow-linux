
//
// Lightweight structured logging for the LogiOptionsLinux CLI / daemon.
//
// This header is intentionally header-only, dependency-free, and side-effect
// free.  It exposes:
//   - `log::Level`             – a small enum of severity levels
//   - `log::setLevel()`        – runtime threshold (default = Info)
//   - `log::log(level, parts…)` – stream a single typed record to stderr
//   - `log::info()`, etc.      – convenience wrappers around `log()`
//
// Rationale:
//   Centralising stderr output makes it possible to
//   filter by level and to silence the codebase in production without touching
//   every call site.

#pragma once

#include <atomic>
#include <iostream>
#include <locale>
#include <mutex>
#include <sstream>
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

inline std::atomic<Level>& mutableLevel() {
    static std::atomic<Level> level{Level{LOGI_FLOW_LOG_LEVEL}};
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

template <typename... Parts>
inline void emit(Level level, Parts&&... parts) {
    if (level < mutableLevel().load(std::memory_order_relaxed))
        return;
    std::ostringstream message;
    message.imbue(std::locale::classic());
    message << '[' << levelTag(level) << "] ";
    (message << ... << std::forward<Parts>(parts));
    message << '\n';
    std::lock_guard<std::mutex> guard{mutex()};
    std::cerr << message.str();
}

}  // namespace detail

// Runtime threshold.  When the level argument is below this, the message is
// dropped.  Thread-safe; safe to call once at program start.
inline void setLevel(Level level) noexcept {
    detail::mutableLevel().store(level, std::memory_order_relaxed);
}

inline Level level() noexcept {
    return detail::mutableLevel().load(std::memory_order_relaxed);
}

template <typename... Parts>
inline void log(Level level, Parts&&... parts) {
    detail::emit(level, std::forward<Parts>(parts)...);
}

template <typename... Parts>
inline void trace(Parts&&... parts) {
    log(Level::Trace, std::forward<Parts>(parts)...);
}

template <typename... Parts>
inline void debug(Parts&&... parts) {
    log(Level::Debug, std::forward<Parts>(parts)...);
}

template <typename... Parts>
inline void info(Parts&&... parts) {
    log(Level::Info, std::forward<Parts>(parts)...);
}

template <typename... Parts>
inline void warn(Parts&&... parts) {
    log(Level::Warn, std::forward<Parts>(parts)...);
}

template <typename... Parts>
inline void error(Parts&&... parts) {
    log(Level::Error, std::forward<Parts>(parts)...);
}

}  // namespace logi::log
