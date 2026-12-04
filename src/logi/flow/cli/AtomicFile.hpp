#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace logi::flow::cli {

[[nodiscard]] bool writeTextFileAtomically(const std::filesystem::path& path, std::string_view contents);

[[nodiscard]] bool removeFileIfExists(const std::string& path);

}
