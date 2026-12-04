// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <unistd.h>

#include <filesystem>
#include <iostream>
#include <source_location>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace logi::test {

inline void require(bool condition, std::string_view message,
                    const std::source_location location = std::source_location::current()) {
    if (!condition) {
        std::ostringstream out;
        out << location.file_name() << ':' << location.line() << ": " << message;
        throw std::runtime_error(out.str());
    }
}

class TempDir {
public:
    explicit TempDir(std::string_view prefix = "logi-flow-test-") {
        auto pattern = (std::filesystem::temp_directory_path() / (std::string(prefix) + "XXXXXX")).string();
        char* created = ::mkdtemp(pattern.data());
        require(created != nullptr, "mkdtemp failed");
        path_ = created;
    }

    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }

    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }
    [[nodiscard]] std::filesystem::path file(std::string_view name) const { return path_ / name; }

private:
    std::filesystem::path path_;
};

template <typename F>
int runTestSuite(std::string_view suiteName, F&& body) {
    try {
        body();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << suiteName << " failed: " << error.what() << '\n';
        return 1;
    }
}

}  // namespace logi::test
