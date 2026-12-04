// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace logi::flow::cli {

// Atomically replace `path` with `contents` using a sibling temporary file,
// chunked EINTR-safe writes, fsync, and rename. Parent directories are created
// if absent. Directory durability across power loss is not promised.
[[nodiscard]] bool writeTextFileAtomically(const std::filesystem::path& path, std::string_view contents);

// Remove `path` if it exists; returns true when the file is absent afterward.
[[nodiscard]] bool removeFileIfExists(const std::string& path);

}  // namespace logi::flow::cli
