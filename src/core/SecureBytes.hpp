// SPDX-License-Identifier: GPL-2.0-or-later
//
// SecureBytes — a Bytes-compatible type that securely zeroes its
// memory on destruction.  Use for cryptographic key material
// (session keys, private keys, shared secrets) to prevent residual
// key data from lingering in heap memory after the object is
// destroyed.
//
// SecureBytes is API-compatible with Bytes (std::string) for the
// operations the protocol layer needs: construction, assignment,
// size, data access, clear, empty, substr, comparison.  It is
// move-only to prevent accidental copies of sensitive material.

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

    // Construct from std::string (Bytes) — moves the data and wipes any SSO residue.
    SecureBytes(std::string&& s) noexcept : _data(std::move(s)) { cleanseString(s); }

    // Move-only — prevent accidental copies of key material.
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

    // Move-assign from std::string (Bytes).
    SecureBytes& operator=(std::string&& s) noexcept {
        cleanse();
        _data = std::move(s);
        cleanseString(s);
        return *this;
    }

    // Copy-assign from std::string (Bytes) — for const sources.
    SecureBytes& operator=(const std::string& s) {
        cleanse();
        _data = s;
        return *this;
    }

    // Securely wipe the contents, including any unused tail capacity or SSO buffer.
    void cleanse() noexcept { cleanseString(_data); }

    // Bytes-compatible API subset.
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

    // Explicit read-only view for interop with APIs taking const Bytes&.
    // Kept explicit to avoid silent copies into uncleansed std::string objects.
    [[nodiscard]] const std::string& asBytes() const noexcept { return _data; }

    // Explicit conversion to string_view so secret material never converts
    // silently into non-secret string_view APIs or logs.
    explicit operator std::string_view() const noexcept { return view(); }

    // Constant-time comparison for equal-length buffers.
    [[nodiscard]] bool operator==(std::string_view other) const noexcept {
        if (_data.size() != other.size())
            return false;
        return _data.empty() || CRYPTO_memcmp(_data.data(), other.data(), _data.size()) == 0;
    }
    [[nodiscard]] bool operator!=(std::string_view other) const noexcept { return !(*this == other); }

private:
    static void cleanseString(std::string& s) noexcept {
        const std::size_t cap = s.capacity();
        if (cap > 0) {
            // Reusing existing capacity avoids heap allocation while wiping
            // both shrunk heap tails and inline SSO buffers.
            s.resize(cap, '\0');
            OPENSSL_cleanse(s.data(), cap);
        }
        s.clear();
    }

    std::string _data;
};

}  // namespace logi::core
