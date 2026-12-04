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
    Error(ErrorCode code, std::string message) : _code{code}, _message{std::move(message)} {}

    [[nodiscard]] ErrorCode code() const noexcept { return _code; }
    [[nodiscard]] const std::string& message() const noexcept { return _message; }
    [[nodiscard]] const char* what() const noexcept { return _message.c_str(); }

private:
    ErrorCode _code{ErrorCode::Unknown};
    std::string _message;
};

template <typename T, typename E = Error>
class [[nodiscard]] Result {
public:
    using value_type = T;
    using error_type = E;

    Result(const T& value) : _storage{value} {}
    Result(T&& value) : _storage{std::move(value)} {}
    Result(E error) : _storage{std::move(error)} {}

    [[nodiscard]] bool hasValue() const noexcept { return std::holds_alternative<T>(_storage); }
    [[nodiscard]] explicit operator bool() const noexcept { return hasValue(); }

    [[nodiscard]] T& value() & { return std::get<T>(_storage); }
    [[nodiscard]] const T& value() const& { return std::get<T>(_storage); }
    [[nodiscard]] T&& value() && { return std::move(std::get<T>(_storage)); }

    [[nodiscard]] E& error() & { return std::get<E>(_storage); }
    [[nodiscard]] const E& error() const& { return std::get<E>(_storage); }
    [[nodiscard]] E&& error() && { return std::move(std::get<E>(_storage)); }

    [[nodiscard]] T valueOr(T fallback) const& { return hasValue() ? std::get<T>(_storage) : std::move(fallback); }
    [[nodiscard]] T valueOr(T fallback) && {
        return hasValue() ? std::move(std::get<T>(_storage)) : std::move(fallback);
    }

    template <typename F>
    [[nodiscard]] auto transform(F&& f) const& {
        using U = std::invoke_result_t<F, const T&>;
        if (hasValue())
            return Result<U, E>(std::forward<F>(f)(std::get<T>(_storage)));
        return Result<U, E>(std::get<E>(_storage));
    }

    template <typename F>
    [[nodiscard]] auto transform(F&& f) && {
        using U = std::invoke_result_t<F, T&&>;
        if (hasValue())
            return Result<U, E>(std::forward<F>(f)(std::move(std::get<T>(_storage))));
        return Result<U, E>(std::move(std::get<E>(_storage)));
    }

private:
    std::variant<T, E> _storage{};
};

}
