
//
// `Result<T, E = ErrorCode>` – a small, exception-free error type.
//
// Why not `std::expected`?  `<expected>` is C++23 and the project's MSRV
// (gcc 11 / clang 14) is targeted at C++20.  This header implements the same
// shape (discriminated union of value or error) in ~80 lines so we can use
// it today and migrate to `std::expected` later with a single search/replace.
//
// Usage:
//     logi::core::Result<Bytes> encrypt(...);
//     if (auto r = encrypt(...); !r) { logi::log::error("...: %s", r.error().what()); }
//     else use(r.value());
//
// Notes:
//   * `Result` is non-copyable when the value or error types aren't; it is
//     move-constructible and move-assignable.
//   * `[[nodiscard]]` is applied to all accessors.
//   * The `Error` payload is a lightweight `ErrorCode` enum + a message,
//     suitable for log lines and short error descriptions.

#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <variant>

namespace logi::core {

enum class ErrorCode : std::uint16_t {
    Unknown = 0,
    InvalidArgument = 1,
    OutOfRange = 2,
    Io = 3,
    Timeout = 4,
    Crypto = 5,
    Protocol = 6,
    NotFound = 7,
    AlreadyExists = 8,
    NotConnected = 9,
    PermissionDenied = 10,
    NotImplemented = 11,
    Internal = 12,
    Aborted = 13,
};

class Error {
public:
    Error() = default;
    Error(ErrorCode code, std::string message) : code_{code}, message_{std::move(message)} {}

    [[nodiscard]] ErrorCode code() const noexcept { return code_; }
    [[nodiscard]] const std::string& message() const noexcept { return message_; }
    [[nodiscard]] const char* what() const noexcept { return message_.c_str(); }

private:
    ErrorCode code_{ErrorCode::Unknown};
    std::string message_;
};

template <typename T, typename E = Error>
class [[nodiscard]] Result {
public:
    using value_type = T;
    using error_type = E;

    // Expected-style conversions let callers return either `T` or `E` directly.
    Result(const T& value) : storage_{value} {}
    Result(T&& value) : storage_{std::move(value)} {}
    Result(E error) : storage_{std::move(error)} {}

    // Observers
    [[nodiscard]] bool hasValue() const noexcept { return std::holds_alternative<T>(storage_); }
    [[nodiscard]] explicit operator bool() const noexcept { return hasValue(); }

    [[nodiscard]] T& value() & { return std::get<T>(storage_); }
    [[nodiscard]] const T& value() const& { return std::get<T>(storage_); }
    [[nodiscard]] T&& value() && { return std::move(std::get<T>(storage_)); }

    [[nodiscard]] E& error() & { return std::get<E>(storage_); }
    [[nodiscard]] const E& error() const& { return std::get<E>(storage_); }

    /// Return the contained value or a default if the result is an error.
    [[nodiscard]] T valueOr(T fallback) const { return hasValue() ? std::get<T>(storage_) : std::move(fallback); }

    /// Run `f` on the value if present, regardless of the error state.  Useful
    /// for `logi::log::info("got %zu bytes", r.transform([](auto& b){ return b.size(); }))`
    /// style formatting chains.
    template <typename F>
    [[nodiscard]] auto transform(F&& f) const& {
        using U = std::invoke_result_t<F, const T&>;
        if (hasValue())
            return Result<U, E>(std::forward<F>(f)(std::get<T>(storage_)));
        return Result<U, E>(std::get<E>(storage_));
    }

private:
    std::variant<T, E> storage_{};
};

}  // namespace logi::core
