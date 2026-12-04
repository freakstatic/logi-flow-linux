#include "logi/flow/cli/DeviceSettingsState.hpp"

#include "logi/flow/cli/SocketUtil.hpp"
#include "logi/flow/lib/FlowProtocol.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <iomanip>
#include <ostream>
#include <sstream>
#include <utility>

namespace logi::flow::cli {
namespace {
constexpr std::size_t kMaxBody = std::size_t{16} * 1024;
constexpr std::size_t kMaxFile = kMaxBody * 2 + 1024;

bool privateOwned(int fd, bool directory) {
    struct stat status{};
    return fstat(fd, &status) == 0 && status.st_uid == geteuid() && (status.st_mode & 0077) == 0 &&
           (directory ? S_ISDIR(status.st_mode) : S_ISREG(status.st_mode));
}
}  // namespace

std::optional<std::string> DeviceSettingsState::physicalKey(const ConfiguredFlowDevice& device) {
    if (device.vendorId == 0 || device.productId == 0 || device.uniq.size() > 192)
        return std::nullopt;
    std::string hex;
    for (const unsigned char c : device.uniq) {
        if (c == ':' || c == '-' || std::isspace(c))
            continue;
        if (!std::isxdigit(c))
            return std::nullopt;
        hex.push_back(static_cast<char>(std::tolower(c)));
    }
    bool ok = false;
    const auto serial = lib::hexToBytes(hex, &ok, nullptr);
    if (!ok || serial.size() < 4 || serial.size() > 32 ||
        std::ranges::all_of(serial, [](unsigned char c) { return c == 0; }) ||
        std::ranges::all_of(serial, [](unsigned char c) { return c == 0xff; }))
        return std::nullopt;
    std::ostringstream key;
    key << std::hex << std::setfill('0') << std::setw(4) << device.vendorId << '-' << std::setw(4) << device.productId
        << '-' << hex;
    return key.str();
}

DeviceSettingsState::DeviceSettingsState(std::string stateFile, const std::optional<ConfiguredFlowDevice>& device,
                                         lib::ProtocolIdentity identity, std::ostream& err)
    : _err(err) {
    const auto key = device ? physicalKey(*device) : std::nullopt;
    auto protocol = lib::ProtocolContext::create(std::move(identity));
    if (!key || stateFile.empty() || !protocol) {
        diagnose("persistence disabled: no validated physical mouse identity/VID/PID or codec identity");
        return;
    }
    _key = *key;
    _directory = std::move(stateFile) + ".device-settings";
    _path = _directory + '/' + _key + ".conf";
    _protocol = std::move(protocol.value());
}

void DeviceSettingsState::diagnose(const std::string& reason) const {
    _err << "device Settings snapshot: " << reason;
    if (!_path.empty())
        _err << " (" << _path << ')';
    _err << '\n';
}

bool DeviceSettingsState::validate(const lib::Bytes& body) const {
    if (!_protocol || body.empty() || body.size() > kMaxBody) {
        diagnose("rejected empty/oversize body or disabled identity");
        return false;
    }
    const auto parsed = lib::parseFarsPacketResult(body);
    if (!parsed || parsed.value().klass != "SettingsPacket") {
        diagnose("rejected invalid FARS class/format");
        return false;
    }
    if (!_protocol->settings(parsed.value().payload)) {
        diagnose("rejected Settings schema or configured protocol device identity mismatch");
        return false;
    }
    if (body != lib::makeFarsPacket("SettingsPacket", 1, parsed.value().payload)) {
        diagnose("rejected Settings version/noncanonical or trailing bytes");
        return false;
    }
    return true;
}

void DeviceSettingsState::load() {
    if (_loaded)
        return;
    _loaded = true;
    if (!enabled())
        return;
    const UniqueFd directory(open(_directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!directory) {
        if (errno != ENOENT)
            diagnose("cannot open private snapshot directory: " + std::string(std::strerror(errno)));
        return;
    }
    if (!privateOwned(directory.get(), true)) {
        diagnose("rejected unsafe snapshot directory ownership/mode");
        return;
    }
    const UniqueFd file(
        openat(directory.get(), (_key + ".conf").c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (!file) {
        if (errno != ENOENT)
            diagnose("cannot open snapshot: " + std::string(std::strerror(errno)));
        return;
    }
    struct stat status{};
    if (!privateOwned(file.get(), false) || fstat(file.get(), &status) != 0 || status.st_size < 0 ||
        static_cast<std::uintmax_t>(status.st_size) > kMaxFile) {
        diagnose("rejected unsafe/oversize snapshot file");
        return;
    }
    std::string text;
    std::array<char, 4096> buffer{};
    for (;;) {
        const auto count = read(file.get(), buffer.data(), buffer.size());
        if (count < 0 && errno == EINTR)
            continue;
        if (count < 0 || text.size() + static_cast<std::size_t>(count) > kMaxFile) {
            diagnose("snapshot read failed or exceeded size bound");
            return;
        }
        if (count == 0)
            break;
        text.append(buffer.data(), static_cast<std::size_t>(count));
    }
    const auto prefix = "version=1\nkey=" + _key + "\nbodyhex=";
    if (!text.starts_with(prefix) || !text.ends_with('\n')) {
        diagnose("rejected snapshot format/version/physical key");
        return;
    }
    const auto hex = text.substr(prefix.size(), text.size() - prefix.size() - 1);
    if (hex.size() > kMaxBody * 2 || hex.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) {
        diagnose("rejected snapshot body hex/size");
        return;
    }
    bool ok = false;
    auto body = lib::hexToBytes(hex, &ok, nullptr);
    if (!ok || !validate(body)) {
        if (!ok)
            diagnose("rejected malformed snapshot body hex");
        return;
    }
    _body = std::move(body);
}

bool DeviceSettingsState::update(const lib::Bytes& body) {
    if (!enabled())
        return false;
    if (!validate(body))
        return false;
    _loaded = true;
    _body = body;
    return save();
}

bool DeviceSettingsState::clearPeerTopology(const std::string& localHost, std::uint32_t localChannel) {
    if (!enabled() || _body.empty())
        return true;
    const auto packet = lib::parseFarsPacketResult(_body);
    if (!packet)
        return false;
    const auto settings = _protocol->settings(packet.value().payload);
    if (!settings)
        return false;
    const bool hasPeer = std::ranges::any_of(
        settings.value().rows, [&](const auto& row) { return !row.hostName.empty() && row.hostName != localHost; });
    if (!hasPeer)
        return true;

    // Native reset starts from default preferences, advances the current
    // revision once, then SetSettings restores only the local hostname. Both
    // keyboard channels/identity remain unknown; no packet is sent here.
    const lib::SettingsPacket local{
        .localHostName = localHost,
        .localChannel = localChannel,
        .peerHostName = {},
        .counter = settings.value().counter + 1U,
        .templateRows = {},
        .preferences = lib::SettingsPreferences{},
    };
    const auto normalized = _protocol->settingsBody(local);
    if (!normalized) {
        diagnose("could not normalize device Settings after explicit unpair");
        return false;
    }
    return update(normalized.value());
}

bool DeviceSettingsState::save() const {
    if (mkdir(_directory.c_str(), 0700) != 0 && errno != EEXIST) {
        diagnose("cannot create private snapshot directory: " + std::string(std::strerror(errno)));
        return false;
    }
    const UniqueFd directory(open(_directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (!directory || !privateOwned(directory.get(), true)) {
        diagnose("cannot save in unsafe/unavailable snapshot directory");
        return false;
    }
    static std::atomic<unsigned long> sequence{0};
    std::string temporary;
    UniqueFd fd;
    for (int attempt = 0; attempt < 32; ++attempt) {
        temporary = ".settings-" + std::to_string(getpid()) + '-' + std::to_string(sequence++);
        fd.reset(
            openat(directory.get(), temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
        if (fd || errno != EEXIST)
            break;
    }
    if (!fd) {
        diagnose("cannot create atomic snapshot temporary file: " + std::string(std::strerror(errno)));
        return false;
    }
    const auto text = "version=1\nkey=" + _key + "\nbodyhex=" + lib::bytesToHex(_body) + '\n';
    std::size_t offset = 0;
    while (offset < text.size()) {
        const auto count = write(fd.get(), text.data() + offset, text.size() - offset);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            break;
        offset += static_cast<std::size_t>(count);
    }
    int synced;
    do {
        synced = fsync(fd.get());
    } while (synced < 0 && errno == EINTR);
    const bool closed = close(fd.release()) == 0;
    if (offset != text.size() || synced != 0 || !closed ||
        renameat(directory.get(), temporary.c_str(), directory.get(), (_key + ".conf").c_str()) != 0) {
        unlinkat(directory.get(), temporary.c_str(), 0);
        diagnose("atomic save failed; previous disk snapshot unchanged, latest body retained in memory");
        return false;
    }
    // Rename is the commit. A directory-sync failure cannot roll it back.
    do {
        synced = fsync(directory.get());
    } while (synced < 0 && errno == EINTR);
    if (synced != 0)
        diagnose("warning: snapshot committed but directory sync failed");
    return true;
}

}  // namespace logi::flow::cli
