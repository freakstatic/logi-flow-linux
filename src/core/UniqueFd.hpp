#pragma once

#include <unistd.h>

#include <utility>

namespace logi::core {

class UniqueFd {
public:
    constexpr UniqueFd() noexcept = default;
    explicit constexpr UniqueFd(int fd) noexcept : _fd(fd) {}
    ~UniqueFd() { reset(); }

    UniqueFd(const UniqueFd&) = delete;
    UniqueFd& operator=(const UniqueFd&) = delete;

    constexpr UniqueFd(UniqueFd&& other) noexcept : _fd(std::exchange(other._fd, -1)) {}
    UniqueFd& operator=(UniqueFd&& other) noexcept {
        if (this != &other)
            reset(std::exchange(other._fd, -1));
        return *this;
    }

    [[nodiscard]] constexpr int get() const noexcept { return _fd; }
    [[nodiscard]] constexpr bool valid() const noexcept { return _fd >= 0; }
    [[nodiscard]] explicit constexpr operator bool() const noexcept { return valid(); }

    [[nodiscard]] constexpr int release() noexcept { return std::exchange(_fd, -1); }

    void reset(int fd = -1) noexcept {
        if (_fd >= 0)
            ::close(_fd);
        _fd = fd;
    }

private:
    int _fd = -1;
};

}  // namespace logi::core
