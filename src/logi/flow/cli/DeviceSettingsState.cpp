#include "logi/flow/cli/DeviceSettingsState.hpp"

#include "logi/flow/lib/FlowProtocol.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <iomanip>
#include <ostream>
#include <sstream>
#include <utility>

namespace logi::flow::cli {
namespace {
constexpr std::size_t kMaxBody = 16 * 1024;
constexpr std::size_t kMaxFile = kMaxBody * 2 + 1024;

struct File {
    int fd;
    ~File() { if (fd >= 0) close(fd); }
};

bool privateOwned(int fd, bool directory) {
    struct stat status{};
    return fstat(fd, &status) == 0 && status.st_uid == geteuid() &&
           (status.st_mode & 0077) == 0 &&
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
        std::all_of(serial.begin(), serial.end(), [](unsigned char c) { return c == 0; }) ||
        std::all_of(serial.begin(), serial.end(), [](unsigned char c) { return c == 0xff; }))
        return std::nullopt;
    std::ostringstream key;
    key << std::hex << std::setfill('0') << std::setw(4) << device.vendorId << '-'
        << std::setw(4) << device.productId << '-' << hex;
    return key.str();
}

DeviceSettingsState::DeviceSettingsState(std::string stateFile, const std::optional<ConfiguredFlowDevice>& device,
                                         lib::ProtocolIdentity identity, std::ostream& err)
    : err_(err) {
    const auto key = device ? physicalKey(*device) : std::nullopt;
    auto protocol = lib::ProtocolContext::create(std::move(identity));
    if (!key || stateFile.empty() || !protocol) {
        diagnose("persistence disabled: no validated physical mouse identity/VID/PID or codec identity");
        return;
    }
    key_ = *key;
    directory_ = std::move(stateFile) + ".device-settings";
    path_ = directory_ + '/' + key_ + ".conf";
    protocol_ = std::move(protocol.value());
}

void DeviceSettingsState::diagnose(const std::string& reason) const {
    err_ << "device Settings snapshot: " << reason;
    if (!path_.empty())
        err_ << " (" << path_ << ')';
    err_ << '\n';
}

bool DeviceSettingsState::validate(const lib::Bytes& body) const {
    if (!protocol_ || body.empty() || body.size() > kMaxBody) {
        diagnose("rejected empty/oversize body or disabled identity");
        return false;
    }
    const auto parsed = lib::parseFarsPacketResult(body);
    if (!parsed || parsed.value().klass != "SettingsPacket") {
        diagnose("rejected invalid FARS class/format");
        return false;
    }
    if (!protocol_->settings(parsed.value().payload)) {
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
    if (loaded_)
        return;
    loaded_ = true;
    if (!enabled())
        return;
    const File directory{open(directory_.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)};
    if (directory.fd < 0) {
        if (errno != ENOENT)
            diagnose("cannot open private snapshot directory: " + std::string(std::strerror(errno)));
        return;
    }
    if (!privateOwned(directory.fd, true)) {
        diagnose("rejected unsafe snapshot directory ownership/mode");
        return;
    }
    const File file{openat(directory.fd, (key_ + ".conf").c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)};
    if (file.fd < 0) {
        if (errno != ENOENT)
            diagnose("cannot open snapshot: " + std::string(std::strerror(errno)));
        return;
    }
    struct stat status{};
    if (!privateOwned(file.fd, false) || fstat(file.fd, &status) != 0 || status.st_size < 0 ||
        static_cast<std::uintmax_t>(status.st_size) > kMaxFile) {
        diagnose("rejected unsafe/oversize snapshot file");
        return;
    }
    std::string text;
    char buffer[4096];
    for (;;) {
        const auto count = read(file.fd, buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR)
            continue;
        if (count < 0 || text.size() + static_cast<std::size_t>(count) > kMaxFile) {
            diagnose("snapshot read failed or exceeded size bound");
            return;
        }
        if (count == 0)
            break;
        text.append(buffer, static_cast<std::size_t>(count));
    }
    const auto prefix = "version=1\nkey=" + key_ + "\nbodyhex=";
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
    body_ = std::move(body);
}

bool DeviceSettingsState::update(const lib::Bytes& body) {
    if (!enabled())
        return false;
    if (!validate(body))
        return false;
    loaded_ = true;
    body_ = body;
    return save();
}

bool DeviceSettingsState::clearPeerTopology(const std::string& localHost, std::uint32_t localChannel) {
    if (!enabled() || body_.empty())
        return true;
    const auto packet = lib::parseFarsPacketResult(body_);
    if (!packet)
        return false;
    const auto settings = protocol_->settings(packet.value().payload);
    if (!settings)
        return false;
    const bool hasPeer = std::any_of(settings.value().rows.begin(), settings.value().rows.end(), [&](const auto& row) {
        return !row.hostName.empty() && row.hostName != localHost;
    });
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
    const auto normalized = protocol_->settingsBody(local);
    if (!normalized) {
        diagnose("could not normalize device Settings after explicit unpair");
        return false;
    }
    return update(normalized.value());
}

bool DeviceSettingsState::save() const {
    if (mkdir(directory_.c_str(), 0700) != 0 && errno != EEXIST) {
        diagnose("cannot create private snapshot directory: " + std::string(std::strerror(errno)));
        return false;
    }
    const File directory{open(directory_.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)};
    if (directory.fd < 0 || !privateOwned(directory.fd, true)) {
        diagnose("cannot save in unsafe/unavailable snapshot directory");
        return false;
    }
    static std::atomic<unsigned long> sequence{0};
    std::string temporary;
    int fd = -1;
    for (int attempt = 0; attempt < 32; ++attempt) {
        temporary = ".settings-" + std::to_string(getpid()) + '-' + std::to_string(sequence++);
        fd = openat(directory.fd, temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (fd >= 0 || errno != EEXIST)
            break;
    }
    if (fd < 0) {
        diagnose("cannot create atomic snapshot temporary file: " + std::string(std::strerror(errno)));
        return false;
    }
    const auto text = "version=1\nkey=" + key_ + "\nbodyhex=" + lib::bytesToHex(body_) + '\n';
    std::size_t offset = 0;
    while (offset < text.size()) {
        const auto count = write(fd, text.data() + offset, text.size() - offset);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            break;
        offset += static_cast<std::size_t>(count);
    }
    int synced;
    do { synced = fsync(fd); } while (synced < 0 && errno == EINTR);
    const bool closed = close(fd) == 0;
    if (offset != text.size() || synced != 0 || !closed ||
        renameat(directory.fd, temporary.c_str(), directory.fd, (key_ + ".conf").c_str()) != 0) {
        unlinkat(directory.fd, temporary.c_str(), 0);
        diagnose("atomic save failed; previous disk snapshot unchanged, latest body retained in memory");
        return false;
    }
    // Rename is the commit. A directory-sync failure cannot roll it back.
    do { synced = fsync(directory.fd); } while (synced < 0 && errno == EINTR);
    if (synced != 0)
        diagnose("warning: snapshot committed but directory sync failed");
    return true;
}

}  // namespace logi::flow::cli
