#include "logi/flow/cli/DaemonSettings.hpp"

#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

// These tests never enumerate or open real devices.
namespace logi::flow::cli {
std::vector<HidRawDeviceInfo> enumerateHidrawDevices() {
    return {};
}
}  // namespace logi::flow::cli

namespace {
namespace cli = logi::flow::cli;
namespace fs = std::filesystem;

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

std::string readFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

struct TempDirectory {
    fs::path path;
    TempDirectory() {
        const auto base = fs::exists("/tmp/opencode") ? fs::path("/tmp/opencode") : fs::temp_directory_path();
        auto pattern = (base / "flow-daemon-settings-test-XXXXXX").string();
        require(mkdtemp(pattern.data()) != nullptr, "temporary directory failed");
        path = pattern;
    }
    ~TempDirectory() {
        std::error_code ignored;
        fs::remove_all(path, ignored);  // Only this test's unique directory.
    }
};

void atomicSettings() {
    TempDirectory temp;
    const auto path = temp.path / "config/settings.conf";
    cli::ConfiguredFlowDevice mouse;
    mouse.path = "/dev/fixture-mouse";
    mouse.hidName = "test mouse";
    mouse.uniq = "mouse-serial";
    mouse.vendorId = 0x046d;
    mouse.productId = 0x4082;
    mouse.lastKnownFlowChannel = 0;
    mouse.protocolDeviceId = 123;
    cli::DaemonSettings settings;
    settings.flowDevice = mouse;
    require(cli::saveDaemonSettings(path.string(), settings), "initial save failed");
    const auto original = readFile(path);
    settings.keyboardDevice = mouse;
    settings.keyboardDevice->path = "/dev/fixture-keyboard";
    settings.keyboardDevice->uniq = "keyboard-serial";
    settings.keyboardDevice->lastKnownFlowChannel = 2;
    for (const rlim_t bytes : {0, 16}) {
        const auto child = fork();
        require(child >= 0, "writer fork failed");
        if (child == 0) {
            std::signal(SIGXFSZ, SIG_IGN);
            const rlimit limit{bytes, bytes};
            if (setrlimit(RLIMIT_FSIZE, &limit) != 0)
                _exit(2);
            _exit(cli::saveDaemonSettings(path.string(), settings) ? 1 : 0);
        }
        int status = 0;
        pid_t waited;
        do {
            waited = waitpid(child, &status, 0);
        } while (waited < 0 && errno == EINTR);
        require(waited == child && WIFEXITED(status) && WEXITSTATUS(status) == 0,
                "zero/partial write failure reported success");
        require(readFile(path) == original, "failed save damaged existing configuration");
        require(!cli::loadDaemonSettings(path.string()).keyboardDevice, "failed save persisted the new keyboard");
        require(std::distance(fs::directory_iterator(path.parent_path()), fs::directory_iterator{}) == 1,
                "failed write left a temporary file");
    }
    require(cli::saveDaemonSettings(path.string(), settings), "save did not recover after failed writes");
    const auto loaded = cli::loadDaemonSettings(path.string());
    require(loaded.flowDevice && loaded.keyboardDevice && loaded.flowDevice->path == mouse.path &&
                loaded.flowDevice->uniq == mouse.uniq && loaded.flowDevice->vendorId == mouse.vendorId &&
                loaded.flowDevice->productId == mouse.productId &&
                loaded.flowDevice->protocolDeviceId == mouse.protocolDeviceId &&
                loaded.flowDevice->lastKnownFlowChannel == 0 &&
                loaded.keyboardDevice->path == settings.keyboardDevice->path &&
                loaded.keyboardDevice->lastKnownFlowChannel == 2,
            "replacement did not round trip both configured devices");
    require((fs::status(path).permissions() & fs::perms::all) == (fs::perms::owner_read | fs::perms::owner_write),
            "saved settings are not private");

    const auto blocked = path.parent_path() / "blocked.conf";
    fs::create_directory(blocked);
    std::ofstream(blocked / "marker") << "keep";
    require(!cli::saveDaemonSettings(blocked.string(), settings), "rename failure reported success");
    require(readFile(blocked / "marker") == "keep" && readFile(path) != original,
            "rename failure damaged existing files");
    require(std::distance(fs::directory_iterator(path.parent_path()), fs::directory_iterator{}) == 2,
            "rename failure left a temporary file");
    require(!cli::saveDaemonSettings((path / "invalid-parent").string(), settings) &&
                !cli::saveDaemonSettings("", settings),
            "invalid destination reported success");
    require(cli::saveDaemonSettings(path.string(), {}) && readFile(path).empty(),
            "empty configuration could not replace existing settings");
}
}  // namespace

int main() {
    try {
        atomicSettings();
        std::cout << "daemon settings persistence tests passed\n";
    } catch (const std::exception& error) {
        std::cerr << "daemon settings persistence test failed: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
