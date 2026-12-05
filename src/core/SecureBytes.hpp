#pragma once

#include <openssl/crypto.h>

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace logi::core {

class SecureBytes {
public:
    SecureBytes() = default;
    explicit SecureBytes(std::size_t n, char ch = '\0') : _data(n, ch) {}
    SecureBytes(const char* s, std::size_t n) : _data(s, n) {}
    explicit SecureBytes(std::string_view sv) : _data(sv) {}

    explicit SecureBytes(std::string&& s) noexcept : _data(std::move(s)) { cleanseString(s); }

    SecureBytes(const SecureBytes&) = delete;
    SecureBytes& operator=(const SecureBytes&) = delete;
    SecureBytes(SecureBytes&& other) noexcept : _data(std::move(other._data)) { other.cleanse(); }
    SecureBytes& operator=(SecureBytes&& other) noexcept {
        if (this != &other) {
            cleanse();
            _data = std::move(other._data);
            other.cleanse();
        }
        return *this;
    }

    ~SecureBytes() { cleanse(); }

    SecureBytes& operator=(std::string&& s) noexcept {
        cleanse();
        _data = std::move(s);
        cleanseString(s);
        return *this;
    }

    SecureBytes& operator=(const std::string& s) {
        cleanse();
        _data = s;
        return *this;
    }

    void cleanse() noexcept { cleanseString(_data); }

    [[nodiscard]] const char* data() const noexcept { return _data.data(); }
    [[nodiscard]] char* data() noexcept { return _data.data(); }
    [[nodiscard]] std::size_t size() const noexcept { return _data.size(); }
    [[nodiscard]] bool empty() const noexcept { return _data.empty(); }
    [[nodiscard]] const char* c_str() const noexcept { return _data.c_str(); }

    void clear() noexcept { cleanse(); }
    void resize(std::size_t n) {
        if (n < _data.size()) {
            OPENSSL_cleanse(_data.data() + n, _data.size() - n);
            _data.resize(n);
            return;
        }
        if (n > _data.capacity()) {
            std::string next(n, '\0');
            if (!_data.empty())
                next.replace(0, _data.size(), _data);
            cleanse();
            _data = std::move(next);
            cleanseString(next);
            return;
        }
        _data.resize(n);
    }
    void reserve(std::size_t n) {
        if (n <= _data.capacity())
            return;
        std::string next;
        next.reserve(n);
        next.assign(_data);
        cleanse();
        _data = std::move(next);
        cleanseString(next);
    }

    [[nodiscard]] std::string_view view() const noexcept { return {_data.data(), _data.size()}; }
    [[nodiscard]] std::span<const std::byte> span() const noexcept {
        return std::as_bytes(std::span<const char>{_data.data(), _data.size()});
    }

    [[nodiscard]] const std::string& asBytes() const noexcept { return _data; }

    explicit operator std::string_view() const noexcept { return view(); }

    [[nodiscard]] bool operator==(std::string_view other) const noexcept {
        if (_data.size() != other.size())
            return false;
        return _data.empty() || CRYPTO_memcmp(_data.data(), other.data(), _data.size()) == 0;
    }
    [[nodiscard]] bool operator!=(std::string_view other) const noexcept { return !(*this == other); }

private:
    static void cleanseString(std::string& s) noexcept {
        s.clear();
        const std::size_t cap = s.capacity();
        if (cap > 0) {
            s.resize(cap, '\0');
            OPENSSL_cleanse(s.data(), cap);
        }
        s.clear();
    }

    std::string _data;
};

}
