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

#ifdef LOGI_FLOW_LOG_LEVEL
inline constexpr Level kDefaultLevel{static_cast<Level>(LOGI_FLOW_LOG_LEVEL)};
#elif defined(NDEBUG)
inline constexpr Level kDefaultLevel{Level::Info};
#else
inline constexpr Level kDefaultLevel{Level::Debug};
#endif

namespace detail {

inline std::atomic<Level>& mutableLevel() {
    static std::atomic<Level> level{kDefaultLevel};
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
    std::scoped_lock guard{mutex()};
    std::cerr << message.str();
}

}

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

}
