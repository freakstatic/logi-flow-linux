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
#include <string>
#include <string_view>
#include <utility>

namespace logi::core {

class SecureBytes {
public:
    SecureBytes() = default;
    explicit SecureBytes(std::size_t n, char ch = '\0') : data_(n, ch) {}
    SecureBytes(const char* s, std::size_t n) : data_(s, n) {}
    explicit SecureBytes(std::string_view sv) : data_(sv) {}

    // Construct from std::string (Bytes) — moves the data.
    SecureBytes(std::string&& s) : data_(std::move(s)) {}

    // Move-only — prevent accidental copies of key material.
    SecureBytes(const SecureBytes&) = delete;
    SecureBytes& operator=(const SecureBytes&) = delete;
    SecureBytes(SecureBytes&& other) noexcept = default;
    SecureBytes& operator=(SecureBytes&& other) noexcept {
        if (this != &other) {
            cleanse();
            data_ = std::move(other.data_);
        }
        return *this;
    }

    ~SecureBytes() { cleanse(); }

    // Move-assign from std::string (Bytes).
    SecureBytes& operator=(std::string&& s) noexcept {
        cleanse();
        data_ = std::move(s);
        return *this;
    }

    // Copy-assign from std::string (Bytes) — for const sources.
    SecureBytes& operator=(const std::string& s) {
        cleanse();
        data_ = s;
        return *this;
    }

    // Securely wipe the contents.
    void cleanse() noexcept {
        if (!data_.empty())
            OPENSSL_cleanse(data_.data(), data_.size());
        data_.clear();
    }

    // Bytes-compatible API subset.
    [[nodiscard]] const char* data() const noexcept { return data_.data(); }
    [[nodiscard]] char* data() noexcept { return data_.data(); }
    [[nodiscard]] std::size_t size() const noexcept { return data_.size(); }
    [[nodiscard]] bool empty() const noexcept { return data_.empty(); }
    [[nodiscard]] const char* c_str() const noexcept { return data_.c_str(); }

    void clear() { cleanse(); }
    void resize(std::size_t n) { data_.resize(n); }
    void reserve(std::size_t n) { data_.reserve(n); }

    [[nodiscard]] std::string_view view() const noexcept { return {data_.data(), data_.size()}; }

    // Allow implicit conversion to string_view for read-only interop
    // with existing APIs that take Bytes (std::string).
    operator std::string_view() const noexcept { return view(); }

    // Allow implicit conversion to const std::string& for read-only
    // interop with existing APIs that take const Bytes&.
    operator const std::string&() const noexcept { return data_; }

    // Comparison.
    bool operator==(std::string_view other) const noexcept { return view() == other; }
    bool operator!=(std::string_view other) const noexcept { return view() != other; }

private:
    std::string data_;
};

}  // namespace logi::core
