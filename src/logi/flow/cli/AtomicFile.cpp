// SPDX-License-Identifier: GPL-2.0-or-later

#include "logi/flow/cli/AtomicFile.hpp"

#include "logi/flow/cli/SocketUtil.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <system_error>

namespace logi::flow::cli {

bool writeTextFileAtomically(const std::filesystem::path& path, std::string_view contents) {
    if (path.empty())
        return false;
    std::error_code ec;
    const auto parent = path.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec)
            return false;
    }

    auto temporary = (parent / ("." + path.filename().string() + ".tmp.XXXXXX")).string();
    UniqueFd file(mkostemp(temporary.data(), O_CLOEXEC));
    if (!file)
        return false;

    struct Cleanup {
        const std::string& path;
        ~Cleanup() { static_cast<void>(unlink(path.c_str())); }
    } cleanup{temporary};

    std::size_t written = 0;
    while (written < contents.size()) {
        const auto n =
            write(file.get(), contents.data() + written, std::min<std::size_t>(contents.size() - written, 65536));
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return false;
        written += static_cast<std::size_t>(n);
    }

    int synced = 0;
    do {
        synced = fsync(file.get());
    } while (synced < 0 && errno == EINTR);
    if (synced < 0 || close(file.release()) != 0)
        return false;

    std::filesystem::rename(temporary, path, ec);
    return !ec;
}

bool removeFileIfExists(const std::string& path) {
    if (path.empty())
        return false;
    std::error_code ec;
    return std::filesystem::remove(path, ec) || !std::filesystem::exists(path, ec);
}

}  // namespace logi::flow::cli
