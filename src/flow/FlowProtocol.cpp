#include "flow/FlowProtocol.h"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstring>
#include <cctype>
#include <string_view>
#include <fstream>
#include <sstream>
#include <filesystem>
#include <fcntl.h>
#include <unistd.h>

namespace logi::flow {

// Forward declaration for runtime device identity (defined later in this TU).
Bytes deviceIdentity();

namespace {

unsigned char byteAt(std::string_view data, std::size_t offset)
{
    return static_cast<unsigned char>(data[offset]);
}

void append(Bytes *out, std::string_view value)
{
    out->append(value.data(), value.size());
}

std::uint8_t u8(char c) { return static_cast<std::uint8_t>(c); }

std::string lowerAscii(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c){ return static_cast<char>(std::tolower(c)); });
    return s;
}

bool startsWithAscii(std::string_view s, std::string_view p)
{
    return s.size() >= p.size() && s.substr(0, p.size()) == p;
}

bool endsWithAscii(std::string_view s, std::string_view p)
{
    return s.size() >= p.size() && s.substr(s.size() - p.size()) == p;
}


constexpr std::string_view kServerHelloBodyTemplateHex =
    "464152532353657276657248656c6c6f5061636b65740001da051d64696e6d3148383532373158424385ee0e885d1527"
    "9231ddbdb3ad83c4c83c6536d7f387216e09bbf03ab72155ee4145434448455f45434453415f4145532d3235362d4743"
    "4d5f534841322d35313246415253334448454b657945786368616e67653a3a444845506172616d73000112041a64cb09"
    "6ecbc8ffd1a3ea839f0ef1b21c7a906b07eb442cc59a94fe7738435001ffffffffffffffffffffffffffffffffffffff"
    "ffffffffffffffffffffffffff014641525319583235353139506172616d73000145f796a0d24d77fe8e2182a75be49b"
    "6b2fdd2a82d552c5325a027a585043cbf5e70101014111534841322d3531320394d5de8fe511ffc6a3424993ac749d65"
    "1eb1eaccc97f8b75e36286ce2ed4d403010146415253275832353531394173796d6d65747269634b6579000187340fd8"
    "c9079fe5c7f68ac3b82e225f35a7149e6ba83cc31cdb9e06a266cfd96e0101008410971be4731a174f2bb2ee8c62222c"
    "d10dcb0e4f362f09c795bdd4ec93e36b";
constexpr std::string_view kClientHelloBodyTemplateHex =
    "4641525323436c69656e7448656c6c6f5061636b657400015e051f4445534b544f502d364a4b43474e30414543444845"
    "5f45434453415f4145532d3235362d47434d5f534841322d35313246415253334448454b657945786368616e67653a3a"
    "444845506172616d7300011204565e743b81a41760b9ec2f78a4e7e626772b8c4bbe713c0c538034baee7a657e01ffff"
    "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff014641525319583235353139506172616d73"
    "00014516c63e22fabd366f6cffa955e8f854d7014bec2ae67e022831f08effc48e7ad50101014111534841322d353132"
    "03443b7b4e6cb7430e4f177001a030d69607e23065f8b504cc33f51eb2cb156dac010146415253275832353531394173"
    "796d6d65747269634b657900018701c8c877f0a744645fa5a05f7374a35af1b99444c37f28a91ff79461ac60ec1e0101"
    "005e1df8ec87e107a546250ab5b7d202d76d03f98ffbe903f9854a6f75f5bdca75";
const std::string kPromoteConnectionBodyTemplateHex = "464152532f50726f6d6f7465436f6e6e656374696f6e5061636b65740001211f4445534b544f502d42485345415039";
} // namespace

Bytes encodeSizeT(std::uint64_t value)
{
    int bytes = 1;
    std::uint64_t tmp = value | 1;
    while (tmp >>= 7)
        ++bytes;

    Bytes out;
    out.reserve(static_cast<std::size_t>(bytes));
    std::uint64_t encoded = ((value << 1) | 1) << (bytes - 1);
    for (int i = 0; i < bytes; ++i) {
        out.push_back(static_cast<char>(encoded & 0xff));
        encoded >>= 8;
    }
    return out;
}

std::uint64_t readEncodedSizeT(const Bytes &data, int offset, int *encodedLength)
{
    if (offset < 0 || offset >= static_cast<int>(data.size())) {
        if (encodedLength) *encodedLength = 0;
        return 0;
    }

    std::uint16_t value = std::uint16_t(byteAt(data, offset)) | 0x100;
    int trailing = 0;
    while ((value & 1) == 0) {
        ++trailing;
        value >>= 1;
    }
    const int length = trailing + 1;
    if (offset + length > static_cast<int>(data.size())) {
        if (encodedLength) *encodedLength = 0;
        return 0;
    }

    std::uint64_t encoded = 0;
    for (int i = 0; i < length; ++i)
        encoded |= std::uint64_t(byteAt(data, offset + i)) << (i * 8);
    if (encodedLength) *encodedLength = length;
    return encoded >> length;
}

void appendSizeT(Bytes *out, std::uint64_t value)
{
    if (out)
        out->append(encodeSizeT(value));
}

void appendU32Be(Bytes *out, std::uint32_t value)
{
    if (!out)
        return;
    out->push_back(static_cast<char>((value >> 24) & 0xff));
    out->push_back(static_cast<char>((value >> 16) & 0xff));
    out->push_back(static_cast<char>((value >> 8) & 0xff));
    out->push_back(static_cast<char>(value & 0xff));
}

std::uint32_t readU32BeAt(const Bytes &data, int offset)
{
    if (offset < 0 || offset + 4 > static_cast<int>(data.size()))
        return 0;
    return (std::uint32_t(byteAt(data, offset)) << 24)
        | (std::uint32_t(byteAt(data, offset + 1)) << 16)
        | (std::uint32_t(byteAt(data, offset + 2)) << 8)
        | std::uint32_t(byteAt(data, offset + 3));
}

Bytes wrapPlaintextWithFlags(const Bytes &body, int randomLength, std::uint8_t flags, std::string *error)
{
    Bytes random = randomBytes(randomLength, error);
    if (static_cast<int>(random.size()) != randomLength)
        return {};
    Bytes extra;
    if (flags & 1) {
        extra = randomBytes(24, error);
        if (extra.size() != 24)
            return {};
    }

    Bytes plaintext;
    plaintext.reserve(2 + random.size() + extra.size() + body.size());
    plaintext.push_back(static_cast<char>(random.size()));
    plaintext.push_back(static_cast<char>(flags));
    plaintext.append(random);
    plaintext.append(extra);
    plaintext.append(body);
    return plaintext;
}

Bytes wrapPlaintext(const Bytes &body, int randomLength, std::string *error)
{
    return wrapPlaintextWithFlags(body, randomLength, 0, error);
}

bool parseFarsPacket(const Bytes &body, FarsPacket *packet)
{
    std::string klass;
    Bytes payload;
    if (!parseFarsPacket(body, &klass, &payload))
        return false;
    if (packet) {
        packet->klass = std::move(klass);
        packet->payload = std::move(payload);
    }
    return true;
}

bool parseFarsPacket(const Bytes &body, std::string *klass, Bytes *payload)
{
    if (body.size() < 8 || !body.starts_with("FARS"))
        return false;
    int i = 4;
    int classLenSize = 0;
    const auto classLen = readEncodedSizeT(body, i, &classLenSize);
    if (classLenSize <= 0 || i + classLenSize + static_cast<int>(classLen) + 2 > static_cast<int>(body.size()))
        return false;
    i += classLenSize;
    const auto classBytes = body.substr(static_cast<std::size_t>(i), static_cast<std::size_t>(classLen));
    i += static_cast<int>(classLen);
    i += 2; // version
    int payloadLenSize = 0;
    const auto payloadLen = readEncodedSizeT(body, i, &payloadLenSize);
    if (payloadLenSize <= 0 || i + payloadLenSize + static_cast<int>(payloadLen) > static_cast<int>(body.size()))
        return false;
    i += payloadLenSize;
    if (klass) *klass = classBytes;
    if (payload) *payload = body.substr(static_cast<std::size_t>(i), static_cast<std::size_t>(payloadLen));
    return true;
}

std::string extractPeerHostName(const Bytes &plaintext)
{
    int offset = plaintextPacketOffset(plaintext);
    Bytes source = offset >= 0 ? plaintext.substr(offset) : plaintext;
    std::string cleaned;
    cleaned.reserve(source.size());
    for (char c : source) {
        auto ch = u8(c);
        cleaned.push_back((ch >= 32 && ch <= 126) ? c : ' ');
    }
    std::string fallback;
    for (std::size_t i = 0; i < cleaned.size();) {
        while (i < cleaned.size() && !std::isalnum(static_cast<unsigned char>(cleaned[i])))
            ++i;
        std::size_t start = i;
        while (i < cleaned.size() && (std::isalnum(static_cast<unsigned char>(cleaned[i])) || cleaned[i] == '_' || cleaned[i] == '-'))
            ++i;
        if (i - start < 3 || i - start > 64)
            continue;
        std::string token = cleaned.substr(start, i - start);
        const bool isProtocolToken = token == "FARS" || token == "LGt" ||
            endsWithAscii(token, "Packet") ||
            token.find("X25519") != std::string::npos ||
            token.find("SHA2") != std::string::npos;
        if (isProtocolToken)
            continue;
        if (fallback.empty())
            fallback = token;
        if (token.find('-') != std::string::npos || startsWithAscii(lowerAscii(token), "desktop"))
            return token;
    }
    return fallback;
}

std::optional<std::uint32_t> extractDiscoveryFlowChannel(const Bytes &payload)
{
    if (payload.size() < 12)
        return std::nullopt;
    return readU32BeAt(payload, 8);
}

std::uint32_t nextFlowChannel(std::uint32_t senderChannel)
{
    if (senderChannel >= 1 && senderChannel <= 3)
        return senderChannel == 3 ? 1 : senderChannel + 1;
    return 1;
}

Bytes buildDiscoveryBody(std::uint32_t channel, std::uint8_t presenceFlag)
{
    Bytes payload;
    payload.append(deviceIdentity());
    appendU32Be(&payload, channel);
    payload.push_back(static_cast<char>(presenceFlag));

    Bytes body;
    append(&body, "FARS");
    appendSizeT(&body, std::string_view("InitiateDiscoveryPacket").size());
    append(&body, "InitiateDiscoveryPacket");
    body.push_back(char(0));
    body.push_back(char(1));
    appendSizeT(&body, payload.size());
    body.append(payload);
    return body;
}

Bytes buildDiscoveryPlaintext(std::uint32_t channel, std::string *error, std::uint8_t presenceFlag, int randomLength)
{
    return wrapPlaintext(buildDiscoveryBody(channel, presenceFlag), randomLength, error);
}

Bytes buildBeaconBody(const std::string &hostName, std::uint32_t channel, std::uint8_t presenceFlag, const Bytes &tail)
{
    Bytes payload;
    payload.append(deviceIdentity());
    appendU32Be(&payload, channel);
    appendSizeT(&payload, hostName.size());
    payload.append(hostName);
    payload.push_back(static_cast<char>(presenceFlag));
    payload.append(tail);

    Bytes body;
    append(&body, "FARS");
    appendSizeT(&body, std::string_view("BeaconPacket").size());
    append(&body, "BeaconPacket");
    body.push_back(char(0));
    body.push_back(char(2));
    appendSizeT(&body, payload.size());
    body.append(payload);
    return body;
}

Bytes buildPingBody(const std::string &hostName, std::uint32_t channel, std::uint8_t presenceFlag)
{
    Bytes payload;
    payload.append(deviceIdentity());
    appendU32Be(&payload, channel);
    appendSizeT(&payload, hostName.size());
    payload.append(hostName);
    payload.push_back(static_cast<char>(presenceFlag));
    payload.append(hexToBytes("e9dd"));

    Bytes body;
    append(&body, "FARS");
    appendSizeT(&body, std::string_view("PingPacket").size());
    append(&body, "PingPacket");
    body.push_back(char(0));
    body.push_back(char(2));
    appendSizeT(&body, payload.size());
    body.append(payload);
    return body;
}


namespace {

// Capture-derived fallback identity (from Windows .172 capture).
// At runtime, deviceIdentity() prefers the UNIQ from the first Logitech HID device.
constexpr std::string_view kFallbackIdentityHex = "0006b0234c477493";
constexpr std::string_view kDefaultAllocator = "DefaultAllocator";
constexpr std::size_t kX25519KeySize = 32;
constexpr int kAesGcmNonceSize = 12;
constexpr int kDeviceDataTailLength = 84;
// Packet-padding constants mirror (these are also in FlowProtocol.h for
// cross-file visibility; the anonymous-namespace copies let us use them
// without qualification inside this TU).
constexpr int kServerHelloPad_ = kServerHelloPad;
constexpr int kHeartbeatPad_ = kHeartbeatPad;
constexpr int kGlobalSetOwnerPad_ = kGlobalSetOwnerPad;
constexpr int kDiscoveryPad_ = kDiscoveryPad;

void setError(std::string *error, std::string message)
{
    if (error)
        *error = std::move(message);
}

} // end anonymous namespace for private helpers

// --- deviceIdentity() is in the logi::flow namespace (not anonymous) so that
//     all functions in this TU, including those in the anonymous namespace
//     above, can call it. The implementation reads from sysfs at first call
//     and caches the result.

Bytes readHidUniqFromSysfs()
{
    // Scan /sys/class/hidraw for Logitech devices with HID_UNIQ.
    // Prefer mouse/master nodes over keyboard nodes: in the Windows captures,
    // the Flow identity suffix matches MX Master 3 UNIQ (4c-47-74-93), not MX Keys.
    struct Candidate { int priority = 0; Bytes uniq; };
    std::optional<Candidate> best;

    for (int i = 0; i < 32; ++i) {
        std::string sysfsPath = "/sys/class/hidraw/hidraw" + std::to_string(i) + "/device/uevent";
        std::ifstream uf(sysfsPath);
        if (!uf) continue;
        std::ostringstream ss;
        ss << uf.rdbuf();
        std::string uevent = ss.str();

        bool isLogitech = false;
        std::string uniq;
        std::string name;
        std::string line;
        std::istringstream iss(uevent);
        while (std::getline(iss, line)) {
            if (line.rfind("HID_ID=", 0) == 0) {
                std::string hidId = line.substr(7);
                std::vector<std::string> parts;
                std::stringstream hs(hidId);
                for (std::string p; std::getline(hs, p, ':'); ) parts.push_back(p);
                if (parts.size() >= 2) {
                    try { isLogitech = (std::stoul(parts[1], nullptr, 16) == 0x046d); } catch (...) {}
                }
            } else if (line.rfind("HID_NAME=", 0) == 0) {
                name = lowerAscii(line.substr(9));
            } else if (line.rfind("HID_UNIQ=", 0) == 0) {
                uniq = line.substr(9);
                while (!uniq.empty() && std::isspace(static_cast<unsigned char>(uniq.back())))
                    uniq.pop_back();
            }
        }
        if (!isLogitech || uniq.empty()) continue;

        std::string hex = uniq;
        hex.erase(std::remove(hex.begin(), hex.end(), '-'), hex.end());
        hex.erase(std::remove(hex.begin(), hex.end(), ':'), hex.end());
        if (hex.empty()) continue;

        bool ok = false;
        Bytes result = hexToBytes(hex, &ok, nullptr);
        if (!ok || result.empty()) continue;

        int priority = 10;
        if (name.find("mouse") != std::string::npos || name.find("master") != std::string::npos)
            priority = 100;
        else if (name.find("keyboard") != std::string::npos || name.find("keys") != std::string::npos)
            priority = 50;

        if (!best || priority > best->priority)
            best = Candidate{priority, result};
    }

    return best ? best->uniq : Bytes{};
}

Bytes deviceIdentity()
{
    // Build 8-byte device identity from the first Logitech HID device found on sysfs.
    // Identity format: 8 bytes = [4-byte prefix] + [4-byte UNIQ suffix].
    // The 4-byte UNIQ suffix comes from the HID_UNIQ sysfs attribute.
    // The 4-byte prefix is derived from HID++ DeviceInfo serial (queried by
    // FlowCli at runtime) or falls back to the capture-derived constant.
    // Since we cannot query HID++ here (that requires an open hidraw fd and
    // protocol logic in FlowCli), we use a deterministic prefix: first 4 bytes
    // of the fallback identity.
    static Bytes cached;
    static bool initialized = false;
    if (initialized) return cached;
    initialized = true;

    Bytes uniq = readHidUniqFromSysfs();
    if (uniq.size() >= 4) {
        // Use the first 4 bytes of the fallback identity as prefix (this will
        // be replaced at runtime by the HID++ DeviceInfo serial once the Flow
        // daemon starts and queries the device). Append the last 4 bytes of
        // the actual HID UNIQ as the suffix.
        bool ok = false;
        Bytes fallback = hexToBytes(std::string(kFallbackIdentityHex), &ok, nullptr);
        Bytes identity;
        if (ok && fallback.size() >= 4)
            identity.append(fallback.substr(0, 4));
        else
            appendU32Be(&identity, 0x0006b023u);
        identity.append(uniq.substr(uniq.size() - 4));
        cached = identity;
        return cached;
    }

    // No Logitech device found with UNIQ — use hardcoded fallback
    bool ok = false;
    cached = hexToBytes(std::string(kFallbackIdentityHex), &ok, nullptr);
    return cached;
}

Bytes makeFarsPacket(std::string_view packetClass, std::uint16_t version, const Bytes &payload)
{
    Bytes body;
    body.reserve(4 + 4 + packetClass.size() + payload.size());
    append(&body, "FARS");
    appendSizeT(&body, packetClass.size());
    append(&body, packetClass);
    body.push_back(static_cast<char>((version >> 8) & 0xff));
    body.push_back(static_cast<char>(version & 0xff));
    appendSizeT(&body, payload.size());
    body.append(payload);
    return body;
}

bool readLengthPrefixedString(const Bytes &data, int offset, std::string *value)
{
    int lengthSize = 0;
    const auto length = readEncodedSizeT(data, offset, &lengthSize);
    const auto payloadOffset = offset + lengthSize;
    if (lengthSize <= 0 || payloadOffset < 0)
        return false;
    if (static_cast<std::uint64_t>(payloadOffset) + length > data.size())
        return false;
    if (value)
        *value = data.substr(static_cast<std::size_t>(payloadOffset), static_cast<std::size_t>(length));
    return true;
}


void appendF32Be(Bytes *out, float value)
{
    appendU32Be(out, std::bit_cast<std::uint32_t>(value));
}

bool replacePacketHostAndResize(Bytes *body, const std::string &hostName, std::string *error)
{
    const Bytes newHost = hostName;
    if (!body || body->empty() || newHost.empty()) {
        setError(error, "invalid hostname replacement");
        return false;
    }

    if (body->size() < 8 || body->substr(0, 4) != "FARS") {
        setError(error, "packet header not found");
        return false;
    }

    int classLengthSize = 0;
    const auto classLength = readEncodedSizeT(*body, 4, &classLengthSize);
    int cursor = 4 + classLengthSize + static_cast<int>(classLength);
    if (classLengthSize <= 0 || cursor + 2 >= static_cast<int>(body->size())) {
        setError(error, "packet class prefix invalid");
        return false;
    }

    if (body->substr(static_cast<std::size_t>(cursor), 2) != Bytes("\0\1", 2)) {
        setError(error, "packet version marker not found");
        return false;
    }

    const int sizeOffset = cursor;
    int oldPacketSizeLength = 0;
    readEncodedSizeT(*body, sizeOffset + 2, &oldPacketSizeLength);
    if (oldPacketSizeLength <= 0) {
        setError(error, "packet size prefix invalid");
        return false;
    }

    const int payloadOffset = sizeOffset + 2 + oldPacketSizeLength;
    int oldHostLengthSize = 0;
    const auto oldHostLength = readEncodedSizeT(*body, payloadOffset, &oldHostLengthSize);
    if (oldHostLengthSize <= 0 ||
        payloadOffset + oldHostLengthSize + static_cast<int>(oldHostLength) > static_cast<int>(body->size())) {
        setError(error, "packet hostname prefix invalid");
        return false;
    }

    body->replace(
        static_cast<std::size_t>(payloadOffset),
        static_cast<std::size_t>(oldHostLengthSize) + static_cast<std::size_t>(oldHostLength),
        encodeSizeT(newHost.size()) + newHost);

    Bytes newPacketSize;
    int newPacketSizeLength = oldPacketSizeLength;
    while (true) {
        const int payloadLength = static_cast<int>(body->size()) - (sizeOffset + 2 + newPacketSizeLength);
        newPacketSize = encodeSizeT(payloadLength);
        if (static_cast<int>(newPacketSize.size()) == newPacketSizeLength)
            break;
        newPacketSizeLength = static_cast<int>(newPacketSize.size());
    }

    body->replace(sizeOffset + 2, oldPacketSizeLength, newPacketSize);
    return true;
}

bool replacePacketHostAndResize(
    Bytes *body,
    const Bytes &oldHost,
    const std::string &hostName,
    std::string *error)
{
    if (oldHost.empty()) {
        setError(error, "invalid hostname replacement");
        return false;
    }
    return replacePacketHostAndResize(body, hostName, error);
}
Bytes wrapPacketBodyWithFlags(const Bytes &body, int randomLength, std::uint8_t flags, std::string *error)
{
    return wrapPlaintextWithFlags(body, randomLength, flags, error);
}

Bytes wrapPacketBody(const Bytes &body, int randomLength, std::string *error)
{
    return wrapPlaintext(body, randomLength, error);
}

Bytes makeDeviceConnectBody(const char *packetClass, const std::string &hostName, std::uint32_t channel)
{
    std::fprintf(stderr, "flowproto %s host=%s channel=%u\n",
                 packetClass, hostName.c_str(), channel);
    std::fflush(stderr);
    Bytes payload;
    payload.append(deviceIdentity());
    appendU32Be(&payload, channel);
    appendSizeT(&payload, hostName.size());
    payload.append(hostName);
    return makeFarsPacket(packetClass, 1, payload);
}

Bytes makeClientDeviceConnectBody(const std::string &hostName, std::uint32_t channel)
{
    return makeDeviceConnectBody("ClientDeviceConnectPacket", hostName, channel);
}

Bytes makeServerDeviceConnectBody(const std::string &hostName, std::uint32_t channel)
{
    return makeDeviceConnectBody("ServerDeviceConnectPacket", hostName, channel);
}

std::optional<DeviceConnectInfo> parseDeviceConnectPayload(const Bytes &payload)
{
    const auto identity = deviceIdentity();
    if (payload.size() < identity.size() + 5 || payload.substr(0, identity.size()) != identity)
        return std::nullopt;

    DeviceConnectInfo info;
    info.channel = readU32BeAt(payload, static_cast<int>(identity.size()));
    if (!readLengthPrefixedString(payload, static_cast<int>(identity.size() + 4), &info.hostName))
        return std::nullopt;
    return info;
}

Bytes makeSettingsBody(
    const std::string &localHostName,
    std::uint32_t localChannel,
    const std::string &peerHostName,
    std::uint32_t peerChannel,
    std::uint32_t settingsCounter,
    bool peerEnabled,
    bool localEnabled,
    std::uint32_t peerKeyboardChannel)
{
    std::fprintf(stderr,
                 "flowproto SettingsPacket localHost=%s localChannel=%u peerHost=%s peerChannel=%u peerKeyboardChannel=%u counter=%u localEnabled=%u peerEnabled=%u\n",
                 localHostName.c_str(),
                 localChannel,
                 peerHostName.c_str(),
                 peerChannel,
                 peerKeyboardChannel,
                 settingsCounter,
                 localEnabled ? 1u : 0u,
                 peerEnabled ? 1u : 0u);
    std::fflush(stderr);
    // Captured Windows SettingsPacket layout after the "horizontal" string:
    //   compact state blob, then one row per Flow host.
    // Each row is: channel(u32be), keyboardChannel(u32be), host(len-prefixed), enabled(u8).
    // Windows' flow/devices XML mirrors this as peerN channel/keyboardChannel.
    // Use ffffffff only for the empty/no-keyboard peer0 row, not for linked hosts.

    const bool includePeerRow = !peerHostName.empty() && peerChannel > 0;
    Bytes payload;
    payload.append(deviceIdentity());
    appendU32Be(&payload, localChannel);
    appendU32Be(&payload, settingsCounter);

    appendSizeT(&payload, std::string_view("horizontal").size());
    payload.append("horizontal");
    payload.append(hexToBytes("0100010100000006b35b42c4573600000000ffffffff0101"));

    // For the local row, current Windows pairing behavior tracks the same zero-based
    // host index in both channel fields. Using a 1-based keyboardChannel regresses
    // peer0 back to peer1 on .27.
    const std::uint32_t localKeyboardChannel = localChannel;

    // Local host row
    appendU32Be(&payload, localChannel);
    appendU32Be(&payload, localKeyboardChannel);
    appendSizeT(&payload, localHostName.size());
    payload.append(localHostName);
    payload.push_back(localEnabled ? 1 : 0);

    // Peer host row (only when we have valid peer info)
    if (includePeerRow) {
        if (peerKeyboardChannel == 0)
            peerKeyboardChannel = peerChannel;
        appendU32Be(&payload, peerChannel);
        appendU32Be(&payload, peerKeyboardChannel);
        appendSizeT(&payload, peerHostName.size());
        payload.append(peerHostName);
        payload.push_back(peerEnabled ? 1 : 0);
    }

    return makeFarsPacket("SettingsPacket", 1, payload);
}

std::uint32_t settingsCounterFromPayload(const Bytes &payload, std::uint32_t fallback)
{
    if (payload.size() < 16)
        return fallback;
    return readU32BeAt(payload, 12);
}

std::vector<SettingsRow> parseSettingsRows(const Bytes &payload)
{
    std::vector<SettingsRow> rows;
    const auto identity = deviceIdentity();
    if (payload.size() < identity.size() + 8 || payload.substr(0, identity.size()) != identity)
        return rows;

    int stringLengthBytes = 0;
    const auto layoutLength = readEncodedSizeT(payload, 16, &stringLengthBytes);
    const int rowsBaseOffset = 16 + stringLengthBytes + static_cast<int>(layoutLength);

    auto hostLooksReasonable = [&](int hostOffset, std::size_t hostLength) {
        if (hostLength == 0 || hostLength > 64 || hostOffset < 0 || hostOffset + static_cast<int>(hostLength) > static_cast<int>(payload.size()))
            return false;
        for (std::size_t i = 0; i < hostLength; ++i) {
            const unsigned char c = byteAt(payload, std::size_t(hostOffset) + i);
            if (!(std::isalnum(c) || c == '-' || c == '_' || c == '.'))
                return false;
        }
        return true;
    };

    auto tryParseFullRow = [&](int rowOffset, SettingsRow *row, int *nextCursor) {
        if (!row || !nextCursor || rowOffset + 9 > static_cast<int>(payload.size()))
            return false;
        const std::uint32_t channel = readU32BeAt(payload, rowOffset);
        const std::uint32_t keyboardChannel = readU32BeAt(payload, rowOffset + 4);
        const bool validChannel = channel <= 8 || channel == 0xffffffffu;
        const bool validKeyboardChannel = keyboardChannel <= 8 || keyboardChannel == 0xffffffffu;
        if (!validChannel || !validKeyboardChannel)
            return false;

        int hostLengthBytes = 0;
        const auto hostLength = readEncodedSizeT(payload, rowOffset + 8, &hostLengthBytes);
        const int hostOffset = rowOffset + 8 + hostLengthBytes;
        const int enabledOffset = hostOffset + static_cast<int>(hostLength);
        if (hostLengthBytes <= 0 || enabledOffset >= static_cast<int>(payload.size()))
            return false;
        const std::uint8_t enabled = static_cast<std::uint8_t>(payload[enabledOffset]);
        if (enabled > 1)
            return false;
        if (hostLength == 0) {
            row->channel = channel;
            row->keyboardChannel = keyboardChannel;
            row->hostName.clear();
            row->enabled = enabled;
            *nextCursor = enabledOffset + 1;
            return true;
        }
        if (!hostLooksReasonable(hostOffset, hostLength))
            return false;

        row->channel = channel;
        row->keyboardChannel = keyboardChannel;
        row->hostName.assign(payload.data() + hostOffset, payload.data() + hostOffset + hostLength);
        row->enabled = enabled;
        *nextCursor = enabledOffset + 1;
        return true;
    };

    auto tryParseCompactZeroRow = [&](int rowOffset, SettingsRow *row, int *nextCursor) {
        if (!row || !nextCursor || rowOffset >= static_cast<int>(payload.size()))
            return false;
        int hostLengthBytes = 0;
        const auto hostLength = readEncodedSizeT(payload, rowOffset, &hostLengthBytes);
        const int hostOffset = rowOffset + hostLengthBytes;
        const int enabledOffset = hostOffset + static_cast<int>(hostLength);
        if (hostLengthBytes <= 0 || enabledOffset >= static_cast<int>(payload.size()) || !hostLooksReasonable(hostOffset, hostLength))
            return false;
        const std::uint8_t enabled = static_cast<std::uint8_t>(payload[enabledOffset]);
        if (enabled > 1)
            return false;

        row->channel = 0;
        row->keyboardChannel = 0;
        row->hostName.assign(payload.data() + hostOffset, payload.data() + hostOffset + hostLength);
        row->enabled = enabled;
        *nextCursor = enabledOffset + 1;
        return true;
    };

    auto tryParseCompactPeerRow = [&](int rowOffset, SettingsRow *row, int *nextCursor) {
        if (!row || !nextCursor || rowOffset + 5 > static_cast<int>(payload.size()))
            return false;
        const std::uint32_t channel = readU32BeAt(payload, rowOffset);
        const bool validChannel = channel <= 8 || channel == 0xffffffffu;
        if (!validChannel)
            return false;

        int hostLengthBytes = 0;
        const auto hostLength = readEncodedSizeT(payload, rowOffset + 4, &hostLengthBytes);
        const int hostOffset = rowOffset + 4 + hostLengthBytes;
        const int enabledOffset = hostOffset + static_cast<int>(hostLength);
        if (hostLengthBytes <= 0 || enabledOffset >= static_cast<int>(payload.size()) || !hostLooksReasonable(hostOffset, hostLength))
            return false;
        const std::uint8_t enabled = static_cast<std::uint8_t>(payload[enabledOffset]);
        if (enabled > 1)
            return false;

        row->channel = channel;
        row->keyboardChannel = channel;
        row->hostName.assign(payload.data() + hostOffset, payload.data() + hostOffset + hostLength);
        row->enabled = enabled;
        *nextCursor = enabledOffset + 1;
        return true;
    };

    auto parseRowsAtOffset = [&](int startOffset, std::vector<SettingsRow> *parsedRows) {
        if (!parsedRows || startOffset < 0 || startOffset >= static_cast<int>(payload.size()))
            return false;
        std::vector<SettingsRow> candidateRows;
        int cursor = startOffset;
        while (cursor < static_cast<int>(payload.size())) {
            SettingsRow row;
            int nextCursor = cursor;
            if (tryParseFullRow(cursor, &row, &nextCursor)
                || tryParseCompactZeroRow(cursor, &row, &nextCursor)
                || tryParseCompactPeerRow(cursor, &row, &nextCursor)) {
                if (!row.hostName.empty())
                    candidateRows.push_back(row);
                cursor = nextCursor;
                continue;
            }
            break;
        }
        if (candidateRows.empty() || cursor != static_cast<int>(payload.size()))
            return false;
        *parsedRows = std::move(candidateRows);
        return true;
    };

    constexpr int kPreferredCompactSettingsStateBlobLength = 24;
    constexpr int kMinCompactSettingsStateBlobLength = 20;
    constexpr int kMaxCompactSettingsStateBlobLength = 28;
    std::vector<SettingsRow> bestRows;
    if (parseRowsAtOffset(rowsBaseOffset + kPreferredCompactSettingsStateBlobLength, &bestRows))
        rows = bestRows;

    for (int blobLength = kMinCompactSettingsStateBlobLength;
         blobLength <= kMaxCompactSettingsStateBlobLength;
         ++blobLength) {
        if (blobLength == kPreferredCompactSettingsStateBlobLength)
            continue;
        std::vector<SettingsRow> candidateRows;
        if (!parseRowsAtOffset(rowsBaseOffset + blobLength, &candidateRows))
            continue;
        if (candidateRows.size() > rows.size())
            rows = std::move(candidateRows);
    }

    return rows;
}

Bytes buildHeartbeatBody(std::uint8_t counter)
{
    return makeFarsPacket("HeartbeatPacket", 1, Bytes(1, static_cast<char>(counter)));
}

Bytes makeInitiateFlowBody(std::uint32_t direction, float normalizedPosition)
{
    normalizedPosition = std::clamp(normalizedPosition, 0.0f, 1.0f);

    Bytes payload;
    appendU32Be(&payload, direction);
    appendF32Be(&payload, normalizedPosition);
    return makeFarsPacket("InitiateFlowPacket", 1, payload);
}

Bytes makeSetCurrentHostBody(std::uint32_t channel)
{
    std::fprintf(stderr, "flowproto SetCurrentHostPacket hostIndex=%u\n", channel);
    std::fflush(stderr);
    Bytes payload;
    appendU32Be(&payload, channel);
    return makeFarsPacket("SetCurrentHostPacket", 1, payload);
}

Bytes makeSetOwnerBody(const std::string &localHostName)
{
    Bytes payload;
    payload.append(hexToBytes("0100"));
    appendSizeT(&payload, localHostName.size());
    payload.append(localHostName);
    payload.push_back(1);
    return makeFarsPacket("SetOwnerPacket", 1, payload);
}

Bytes makeGlobalDataBody(const std::string &hostName, const Bytes &innerBody)
{
    Bytes payload;
    appendSizeT(&payload, hostName.size());
    payload.append(hostName);
    payload.append(hexToBytes("030302"));
    appendSizeT(&payload, innerBody.size());
    payload.push_back(1);
    appendSizeT(&payload, innerBody.size());
    appendSizeT(&payload, kDefaultAllocator.size());
    append(&payload, kDefaultAllocator);
    payload.append(innerBody);
    return makeFarsPacket("GlobalDataPacket", 1, payload);
}

Bytes makeDeviceDataBody(const Bytes &innerFrame, std::uint32_t channel)
{
    Bytes payload;
    payload.append(deviceIdentity());
    appendU32Be(&payload, channel);
    payload.append(hexToBytes("030302"));
    appendSizeT(&payload, innerFrame.size() + kDeviceDataTailLength);
    payload.push_back(1);
    appendSizeT(&payload, innerFrame.size());
    appendSizeT(&payload, kDefaultAllocator.size());
    append(&payload, kDefaultAllocator);
    payload.append(innerFrame);
    payload.append(kDeviceDataTailLength, '\0');
    return makeFarsPacket("DeviceDataPacket", 1, payload);
}

Bytes makeDeviceDataPlaintextForInnerBody(
    const Bytes &innerBody,
    std::uint32_t outerChannel,
    int innerRandomLength,
    int outerRandomLength,
    const Bytes &bootstrapKeyId,
    const Bytes &bootstrapKey,
    std::string *error)
{
    const Bytes innerPlaintext = wrapPacketBody(innerBody, innerRandomLength, error);
    if (innerPlaintext.empty())
        return {};

    const Bytes innerFrame = buildMarconiFrame(
        bootstrapKeyId,
        bootstrapKey,
        innerPlaintext,
        randomBytes(kAesGcmNonceSize, error),
        error);
    if (innerFrame.empty())
        return {};

    return wrapPacketBody(makeDeviceDataBody(innerFrame, outerChannel), outerRandomLength, error);
}

Bytes makeServerConnectDeviceDataPlaintext(
    const std::string &hostName,
    std::uint32_t channel,
    const Bytes &bootstrapKeyId,
    const Bytes &bootstrapKey,
    std::string *error)
{
    return makeDeviceDataPlaintextForInnerBody(
        makeServerDeviceConnectBody(hostName, channel),
        channel,
        kServerConnectInnerPad,
        kServerConnectOuterPad,
        bootstrapKeyId,
        bootstrapKey,
        error);
}

Bytes makeSettingsDeviceDataPlaintext(
    const std::string &localHostName,
    std::uint32_t localChannel,
    const std::string &peerHostName,
    std::uint32_t peerChannel,
    std::uint32_t settingsCounter,
    bool peerEnabled,
    bool localEnabled,
    const Bytes &bootstrapKeyId,
    const Bytes &bootstrapKey,
    std::string *error)
{
    return makeDeviceDataPlaintextForInnerBody(
        makeSettingsBody(
            localHostName,
            localChannel,
            peerHostName,
            peerChannel,
            settingsCounter,
            peerEnabled,
            localEnabled),
        localChannel,
        kSettingsInnerPad,
        kSettingsOuterPad,
        bootstrapKeyId,
        bootstrapKey,
        error);
}

Bytes makeInitiateFlowDeviceDataPlaintext(
    std::uint32_t channel,
    std::uint32_t direction,
    float normalizedPosition,
    int innerRandomLength,
    int outerRandomLength,
    const Bytes &bootstrapKeyId,
    const Bytes &bootstrapKey,
    std::string *error)
{
    return makeDeviceDataPlaintextForInnerBody(
        makeInitiateFlowBody(direction, normalizedPosition),
        channel,
        innerRandomLength,
        outerRandomLength,
        bootstrapKeyId,
        bootstrapKey,
        error);
}

Bytes makeInitiateFlowDeviceDataPlaintext(
    std::uint32_t channel,
    bool reverseDirection,
    const Bytes &bootstrapKeyId,
    const Bytes &bootstrapKey,
    std::string *error)
{
    return makeInitiateFlowDeviceDataPlaintext(
        channel,
        reverseDirection ? 0u : 1u,
        reverseDirection ? kFlowEdgePositionReverse : kFlowEdgePositionForward,
        reverseDirection ? kInitiateFlowReverseInnerPad : kInitiateFlowForwardInnerPad,
        reverseDirection ? kInitiateFlowReverseOuterPad : kInitiateFlowForwardOuterPad,
        bootstrapKeyId,
        bootstrapKey,
        error);
}

Bytes makeSetCurrentHostDeviceDataPlaintext(
    std::uint32_t channel,
    const Bytes &bootstrapKeyId,
    const Bytes &bootstrapKey,
    std::string *error)
{
    return makeDeviceDataPlaintextForInnerBody(
        makeSetCurrentHostBody(channel),
        channel,
        kSetCurrentHostInnerPad,
        kSetCurrentHostOuterPad,
        bootstrapKeyId,
        bootstrapKey,
        error);
}

Bytes makeGlobalSetOwnerPlaintext(const std::string &localHostName, std::string *error)
{
    return wrapPacketBody(makeGlobalDataBody(localHostName, makeSetOwnerBody(localHostName)), kGlobalSetOwnerPad, error);
}

Bytes x25519ObjectMarker()
{
    return Bytes("FARS'X25519AsymmetricKey");
}

std::optional<X25519ObjectInfo> parseFirstX25519Object(const Bytes &body, int fromOffset)
{
    const Bytes marker = x25519ObjectMarker();
    const auto markerIndex = body.find(marker, static_cast<std::size_t>(fromOffset));
    if (markerIndex == Bytes::npos)
        return std::nullopt;

    int cursor = static_cast<int>(markerIndex + marker.size());
    if (cursor + 3 > static_cast<int>(body.size()) || body.substr(cursor, 2) != Bytes("\0\1", 2))
        return std::nullopt;

    int objectSizeLength = 0;
    const auto objectSize = readEncodedSizeT(body, cursor + 2, &objectSizeLength);
    if (objectSizeLength <= 0)
        return std::nullopt;

    const int payloadOffset = cursor + 2 + objectSizeLength;
    const int end = payloadOffset + static_cast<int>(objectSize);
    if (end > static_cast<int>(body.size()))
        return std::nullopt;

    cursor = payloadOffset;
    if (cursor + static_cast<int>(kX25519KeySize) > end)
        return std::nullopt;
    const int idOffset = cursor;
    Bytes objectId = body.substr(cursor, kX25519KeySize);
    cursor += kX25519KeySize;

    int nameLengthSize = 0;
    const auto nameLength = readEncodedSizeT(body, cursor, &nameLengthSize);
    if (nameLengthSize <= 0 || cursor + nameLengthSize + static_cast<int>(nameLength) > end)
        return std::nullopt;
    cursor += nameLengthSize + static_cast<int>(nameLength);

    int descriptionLengthSize = 0;
    const auto descriptionLength = readEncodedSizeT(body, cursor, &descriptionLengthSize);
    if (descriptionLengthSize <= 0 || cursor + descriptionLengthSize + static_cast<int>(descriptionLength) > end)
        return std::nullopt;
    cursor += descriptionLengthSize + static_cast<int>(descriptionLength);

    if (cursor + 1 + static_cast<int>(kX25519KeySize) > end)
        return std::nullopt;
    ++cursor;
    const int keyOffset = cursor;
    Bytes publicKey = body.substr(cursor, kX25519KeySize);
    cursor += kX25519KeySize;
    if (cursor != end)
        return std::nullopt;

    return X25519ObjectInfo{
        .start = static_cast<int>(markerIndex),
        .payloadOffset = payloadOffset,
        .end = end,
        .idOffset = idOffset,
        .keyOffset = keyOffset,
        .object = body.substr(markerIndex, static_cast<std::size_t>(end - static_cast<int>(markerIndex))),
        .id = std::move(objectId),
        .publicKey = std::move(publicKey),
    };
}

Bytes firstSerializedX25519Object(const Bytes &body)
{
    const auto info = parseFirstX25519Object(body);
    return info ? info->object : Bytes();
}

bool patchFirstX25519Object(
    Bytes *body,
    const Bytes &objectId,
    const Bytes &publicKey,
    std::string *error)
{
    if (!body || objectId.size() != kX25519KeySize || publicKey.size() != kX25519KeySize) {
        setError(error, "X25519 object id/public key must be 32 bytes");
        return false;
    }

    const auto info = parseFirstX25519Object(*body);
    if (!info) {
        setError(error, "X25519 object not found");
        return false;
    }

    body->replace(info->idOffset, kX25519KeySize, objectId);
    body->replace(info->keyOffset, kX25519KeySize, publicKey);
    return true;
}

bool extractClientHandshakeMaterial(
    const Bytes &clientBody,
    Bytes *clientPublicKey,
    Bytes *sessionKeyId,
    Bytes *clientObject,
    std::string *error)
{
    const auto info = parseFirstX25519Object(clientBody);
    if (!info) {
        setError(error, "ClientHello X25519 object not found");
        return false;
    }
    if (info->start < 34) {
        setError(error, "ClientHello session keyId offset invalid");
        return false;
    }

    if (clientPublicKey)
        *clientPublicKey = info->publicKey;
    if (sessionKeyId)
        *sessionKeyId = clientBody.substr(info->start - 34, kX25519KeySize);
    if (clientObject)
        *clientObject = info->object;
    return true;
}

bool copyLiveDhePrefix(Bytes *serverBody, const Bytes &clientBody, std::string *error)
{
    if (!serverBody) {
        setError(error, "server body is null");
        return false;
    }

    const Bytes dheMarker = "FARS3DHEKeyExchange::DHEParams";
    const Bytes x25519Marker = x25519ObjectMarker();
    const auto serverDhe = serverBody->find(dheMarker);
    const auto serverX25519 = serverBody->find(x25519Marker, serverDhe);
    const auto clientDhe = clientBody.find(dheMarker);
    const auto clientX25519 = clientBody.find(x25519Marker, clientDhe);

    if (serverDhe == Bytes::npos || serverX25519 == Bytes::npos ||
        clientDhe == Bytes::npos || clientX25519 == Bytes::npos) {
        setError(error, "DHE/X25519 markers missing");
        return false;
    }

    serverBody->replace(
        serverDhe,
        serverX25519 - serverDhe,
        clientBody.substr(clientDhe, clientX25519 - clientDhe));
    return true;
}

PeerServerHandshakeMaterial makePeerServerHelloMaterial(
    const Bytes &clientBody,
    const std::string &localHostName,
    std::string *error)
{
    PeerServerHandshakeMaterial material;
    bool ok = false;
    Bytes body = hexToBytes(std::string(kServerHelloBodyTemplateHex), &ok, error);
    if (!ok)
        return material;

    Bytes clientPublic;
    Bytes sessionKeyId;
    Bytes clientObject;
    if (!extractClientHandshakeMaterial(clientBody, &clientPublic, &sessionKeyId, &clientObject, error))
        return material;

    const auto keyPair = generateX25519KeyPair(error);
    const Bytes serverObjectId = randomBytes(kX25519KeySize, error);
    if (keyPair.privateKey.size() != kX25519KeySize ||
        keyPair.publicKey.size() != kX25519KeySize ||
        serverObjectId.size() != kX25519KeySize) {
        return material;
    }

    if (!copyLiveDhePrefix(&body, clientBody, error) ||
        !patchFirstX25519Object(&body, serverObjectId, keyPair.publicKey, error) ||
        !replacePacketHostAndResize(&body, localHostName, error)) {
        return material;
    }

    const Bytes serverObject = firstSerializedX25519Object(body);
    const Bytes secret = deriveX25519SharedSecret(keyPair.privateKey, clientPublic, error);
    if (secret.size() != kX25519KeySize)
        return material;

    Bytes salt(1, '\x01');
    salt += clientObject;
    salt += serverObject;

    const Bytes sessionKey = deriveFromSecretAndSalt(secret, salt, 32, 1, "SHA512", error);
    if (sessionKey.size() != 32)
        return material;

    material.serverHelloBody = std::move(body);
    material.privateKey = keyPair.privateKey;
    material.publicKey = keyPair.publicKey;
    material.sessionKeyId = std::move(sessionKeyId);
    material.sessionKey = sessionKey;
    material.clientObject = std::move(clientObject);
    material.serverObject = serverObject;
    material.clientPublicKey = std::move(clientPublic);
    return material;
}

PeerClientHelloMaterial makePeerClientHelloMaterial(
    const std::string &localHostName,
    std::string *error)
{
    PeerClientHelloMaterial material;
    bool ok = false;
    Bytes body = hexToBytes(std::string(kClientHelloBodyTemplateHex), &ok, error);
    if (!ok)
        return material;

    const auto keyPair = generateX25519KeyPair(error);
    const Bytes clientObjectId = randomBytes(kX25519KeySize, error);
    if (keyPair.privateKey.size() != kX25519KeySize ||
        keyPair.publicKey.size() != kX25519KeySize ||
        clientObjectId.size() != kX25519KeySize) {
        return material;
    }

    if (!patchFirstX25519Object(&body, clientObjectId, keyPair.publicKey, error) ||
        !replacePacketHostAndResize(&body, localHostName, error)) {
        return material;
    }

    material.clientHelloBody = std::move(body);
    material.privateKey = keyPair.privateKey;
    material.publicKey = keyPair.publicKey;
    return material;
}


PeerClientKeyExchangeMaterial makePeerClientKeyExchangeMaterial(std::string *error)
{
    PeerClientKeyExchangeMaterial material;
    bool ok = false;
    Bytes helloBody = hexToBytes(std::string(kClientHelloBodyTemplateHex), &ok, error);
    if (!ok)
        return material;

    const auto keyPair = generateX25519KeyPair(error);
    const Bytes clientObjectId = randomBytes(kX25519KeySize, error);
    if (keyPair.privateKey.size() != kX25519KeySize ||
        keyPair.publicKey.size() != kX25519KeySize ||
        clientObjectId.size() != kX25519KeySize) {
        return material;
    }

    if (!patchFirstX25519Object(&helloBody, clientObjectId, keyPair.publicKey, error))
        return material;

    std::string klass;
    Bytes helloPayload;
    if (!parseFarsPacket(helloBody, &klass, &helloPayload) || klass != "ClientHelloPacket") {
        setError(error, "ClientHello template parse failed");
        return material;
    }

    int hostLengthSize = 0;
    const auto hostLength = readEncodedSizeT(helloPayload, 0, &hostLengthSize);
    const auto keyExchangePayloadOffset = hostLengthSize + static_cast<int>(hostLength);
    if (hostLengthSize <= 0 ||
        keyExchangePayloadOffset <= 0 ||
        keyExchangePayloadOffset >= static_cast<int>(helloPayload.size())) {
        setError(error, "ClientHello payload host prefix invalid");
        return material;
    }

    Bytes keyExchangePayload = helloPayload.substr(static_cast<std::size_t>(keyExchangePayloadOffset));
    Bytes body = makeFarsPacket("ClientKeyExchangePacket", 1, keyExchangePayload);

    Bytes sessionKeyId;
    Bytes clientObject;
    if (!extractClientHandshakeMaterial(body, nullptr, &sessionKeyId, &clientObject, error))
        return material;

    material.clientKeyExchangeBody = std::move(body);
    material.privateKey = keyPair.privateKey;
    material.publicKey = keyPair.publicKey;
    material.sessionKeyId = std::move(sessionKeyId);
    material.clientObject = std::move(clientObject);
    return material;
}

bool extractDeviceDataInnerFrame(const Bytes &devicePayload, Bytes *innerFrame, std::string *error)
{
    int cursor = 8 + 4 + 3;
    if (static_cast<int>(devicePayload.size()) <= cursor) {
        setError(error, "DeviceData payload too short");
        return false;
    }

    int totalLengthSize = 0;
    readEncodedSizeT(devicePayload, cursor, &totalLengthSize);
    if (totalLengthSize <= 0) {
        setError(error, "DeviceData total length invalid");
        return false;
    }
    cursor += totalLengthSize;

    if (cursor >= static_cast<int>(devicePayload.size()))
        return false;
    ++cursor;

    int innerLengthSize = 0;
    const auto innerLength = readEncodedSizeT(devicePayload, cursor, &innerLengthSize);
    if (innerLengthSize <= 0) {
        setError(error, "DeviceData inner length invalid");
        return false;
    }
    cursor += innerLengthSize;

    int allocatorLengthSize = 0;
    const auto allocatorLength = readEncodedSizeT(devicePayload, cursor, &allocatorLengthSize);
    if (allocatorLengthSize <= 0) {
        setError(error, "DeviceData allocator length invalid");
        return false;
    }
    cursor += allocatorLengthSize + static_cast<int>(allocatorLength);

    if (cursor + static_cast<int>(innerLength) > static_cast<int>(devicePayload.size())) {
        setError(error, "DeviceData inner frame truncated");
        return false;
    }

    if (innerFrame)
        *innerFrame = devicePayload.substr(cursor, static_cast<std::size_t>(innerLength));
    return true;
}

bool decryptInnerDeviceData(
    const Bytes &devicePayload,
    const Bytes &bootstrapKeyId,
    const Bytes &bootstrapKey,
    std::string *innerClass,
    Bytes *innerPayload,
    std::string *error)
{
    Bytes innerFrameBytes;
    if (!extractDeviceDataInnerFrame(devicePayload, &innerFrameBytes, error))
        return false;

    Frame innerFrame;
    if (!parseMarconiFrame(innerFrameBytes, &innerFrame, error))
        return false;

    if (innerFrame.keyId != bootstrapKeyId) {
        setError(error, "DeviceData inner keyId is not bootstrap");
        return false;
    }

    Bytes innerPlaintext;
    if (!decryptAesGcm(innerFrame, bootstrapKey, &innerPlaintext, error))
        return false;

    const int offset = plaintextPacketOffset(innerPlaintext);
    const Bytes innerBody = offset >= 0 ? innerPlaintext.substr(offset) : innerPlaintext;
    return parseFarsPacket(innerBody, innerClass, innerPayload);
}

Bytes makePromoteConnectionBody(const std::string &hostName, std::string *error)
{
    bool ok = false;
    Bytes body = hexToBytes(std::string(kPromoteConnectionBodyTemplateHex), &ok, error);
    if (!ok)
        return {};

    if (!replacePacketHostAndResize(&body, hostName, error))
        return {};

    return body;
}



ClipboardPacketKind classifyClipboardPacket(const std::string &farsClass)
{
    if (farsClass == "ClipboardUpdatePacket")        return ClipboardPacketKind::Update;
    if (farsClass == "FormatDataPacket")             return ClipboardPacketKind::FormatData;
    if (farsClass == "GetFormatDataPacket")          return ClipboardPacketKind::GetFormatData;
    if (farsClass == "ErrorPacket")                  return ClipboardPacketKind::Error;
    if (farsClass == "FileDescriptorsPacket")        return ClipboardPacketKind::FileDescriptors;
    if (farsClass == "FileDataPacket")               return ClipboardPacketKind::FileData;
    if (farsClass == "GetFileDataPacket")            return ClipboardPacketKind::GetFileData;
    if (farsClass == "GetFileDescriptorsPacket")     return ClipboardPacketKind::GetFileDescriptors;
    if (farsClass == "GetFolderFileDescriptorsPacket") return ClipboardPacketKind::GetFolderFileDescriptors;
    return ClipboardPacketKind::Unknown;
}

bool isClipboardPacket(const std::string &farsClass)
{
    return classifyClipboardPacket(farsClass) != ClipboardPacketKind::Unknown;
}

bool parseClipboardUpdatePayload(
    const Bytes &payload,
    std::uint32_t *sequenceId,
    std::vector<std::string> *formats)
{
    if (payload.size() < 4)
        return false;

    int cursor = 0;
    if (sequenceId)
        *sequenceId = readU32BeAt(payload, cursor);
    cursor += 4;

    int formatCountSize = 0;
    const auto formatCount = readEncodedSizeT(payload, cursor, &formatCountSize);
    if (formatCountSize <= 0)
        return false;
    cursor += formatCountSize;

    if (formats)
        formats->clear();

    for (std::uint64_t i = 0; i < formatCount; ++i) {
        int nameLenSize = 0;
        const auto nameLen = readEncodedSizeT(payload, cursor, &nameLenSize);
        if (nameLenSize <= 0 ||
            cursor + nameLenSize + static_cast<int>(nameLen) > static_cast<int>(payload.size()))
            return false;
        cursor += nameLenSize;
        std::string name = payload.substr(
            static_cast<std::size_t>(cursor), static_cast<std::size_t>(nameLen));
        cursor += static_cast<int>(nameLen);
        if (formats)
            formats->push_back(std::move(name));
    }

    return true;
}

bool parseFormatDataPayload(
    const Bytes &payload,
    std::uint32_t *sequenceId,
    std::string *formatName,
    Bytes *data)
{
    if (payload.size() < 4)
        return false;

    int cursor = 0;
    if (sequenceId)
        *sequenceId = readU32BeAt(payload, cursor);
    cursor += 4;

    // format name
    {
        int nameLenSize = 0;
        const auto nameLen = readEncodedSizeT(payload, cursor, &nameLenSize);
        if (nameLenSize <= 0 ||
            cursor + nameLenSize + static_cast<int>(nameLen) > static_cast<int>(payload.size()))
            return false;
        cursor += nameLenSize;
        if (formatName)
            *formatName = payload.substr(
                static_cast<std::size_t>(cursor), static_cast<std::size_t>(nameLen));
        cursor += static_cast<int>(nameLen);
    }

    // data blob
    {
        int dataLenSize = 0;
        const auto dataLen = readEncodedSizeT(payload, cursor, &dataLenSize);
        if (dataLenSize <= 0 ||
            cursor + dataLenSize + static_cast<int>(dataLen) > static_cast<int>(payload.size()))
            return false;
        cursor += dataLenSize;
        if (data)
            *data = payload.substr(
                static_cast<std::size_t>(cursor), static_cast<std::size_t>(dataLen));
        // cursor += static_cast<int>(dataLen); // not needed after we're done
    }

    return true;
}

// --- Builders ---

Bytes makeClipboardUpdateBody(
    std::uint32_t sequenceId,
    const std::vector<std::string> &formatNames)
{
    Bytes payload;
    appendU32Be(&payload, sequenceId);
    appendSizeT(&payload, formatNames.size());
    for (const auto &name : formatNames) {
        appendSizeT(&payload, name.size());
        payload.append(name);
    }
    return makeFarsPacket("ClipboardUpdatePacket", 1, payload);
}

Bytes makeFormatDataBody(
    std::uint32_t sequenceId,
    const std::string &formatName,
    const Bytes &data)
{
    Bytes payload;
    appendU32Be(&payload, sequenceId);
    appendSizeT(&payload, formatName.size());
    payload.append(formatName);
    appendSizeT(&payload, data.size());
    payload.append(data);
    return makeFarsPacket("FormatDataPacket", 1, payload);
}

Bytes makeGetFormatDataBody(
    std::uint32_t sequenceId,
    const std::string &formatName)
{
    Bytes payload;
    appendU32Be(&payload, sequenceId);
    appendSizeT(&payload, formatName.size());
    payload.append(formatName);
    return makeFarsPacket("GetFormatDataPacket", 1, payload);
}

Bytes makeGlobalClipboardPlaintext(
    const std::string &hostName,
    const Bytes &innerBody,
    int padLength,
    std::string *error)
{
    return wrapPacketBody(makeGlobalDataBody(hostName, innerBody), padLength, error);
}


// Keyboard-link metadata for Settings DeviceDataPackets.
// Windows peers (e.g. .27 via Logi Options+) append keyboard-link metadata
// after the bootstrap-encrypted inner frame in DeviceDataPackets. When a
// peer detects our keyboardChannel field in Settings, it replies with its
// own keyboard-link metadata, and we must echo it back.

Bytes makeKeyboardLinkTail(const std::string &deviceUuid, const std::string &deviceType, int tailLength)
{
    Bytes tail;
    tail.push_back('{');
    for (char c : deviceUuid)
        { tail.push_back(c); tail.push_back(0); }
    tail.push_back('}');
    tail.push_back(0);
    for (char c : deviceType)
        { tail.push_back(c); tail.push_back(0); }
    while (static_cast<int>(tail.size()) < tailLength)
        tail.push_back(0);
    if (static_cast<int>(tail.size()) > tailLength)
        tail.resize(tailLength);
    return tail;
}

Bytes makeDeviceDataBody(const Bytes &innerFrame, std::uint32_t channel, const Bytes &kbdLinkTail)
{
    Bytes payload;
    payload.append(deviceIdentity());
    appendU32Be(&payload, channel);
    payload.append(hexToBytes("030302"));
    appendSizeT(&payload, innerFrame.size() + kDeviceDataTailLength);
    payload.push_back(1);
    appendSizeT(&payload, innerFrame.size());
    appendSizeT(&payload, kDefaultAllocator.size());
    append(&payload, kDefaultAllocator);
    payload.append(innerFrame);
    if (kbdLinkTail.size() == static_cast<std::size_t>(kDeviceDataTailLength))
        payload.append(kbdLinkTail);
    else
        payload.append(kDeviceDataTailLength, '\0');
    return makeFarsPacket("DeviceDataPacket", 1, payload);
}

Bytes makeDeviceDataPlaintextForInnerBody(
    const Bytes &innerBody,
    std::uint32_t outerChannel,
    int innerRandomLength,
    int outerRandomLength,
    const Bytes &bootstrapKeyId,
    const Bytes &bootstrapKey,
    const Bytes &kbdLinkTail,
    std::string *error)
{
    const Bytes innerPlaintext = wrapPacketBody(innerBody, innerRandomLength, error);
    if (innerPlaintext.empty())
        return {};

    const Bytes innerFrame = buildMarconiFrame(
        bootstrapKeyId,
        bootstrapKey,
        innerPlaintext,
        randomBytes(kAesGcmNonceSize, error),
        error);
    if (innerFrame.empty())
        return {};

    return wrapPacketBody(makeDeviceDataBody(innerFrame, outerChannel, kbdLinkTail), outerRandomLength, error);
}

Bytes makeSettingsDeviceDataPlaintext(
    const std::string &localHostName,
    std::uint32_t localChannel,
    const std::string &peerHostName,
    std::uint32_t peerChannel,
    std::uint32_t settingsCounter,
    bool peerEnabled,
    bool localEnabled,
    const Bytes &bootstrapKeyId,
    const Bytes &bootstrapKey,
    const Bytes &kbdLinkTail,
    std::string *error)
{
    return makeDeviceDataPlaintextForInnerBody(
        makeSettingsBody(
            localHostName,
            localChannel,
            peerHostName,
            peerChannel,
            settingsCounter,
            peerEnabled,
            localEnabled),
        localChannel,
        kSettingsInnerPad,
        kSettingsOuterPad,
        bootstrapKeyId,
        bootstrapKey,
        kbdLinkTail,
        error);
}

Bytes makeSettingsDeviceDataPlaintext(
    const std::string &localHostName,
    std::uint32_t localChannel,
    const std::string &peerHostName,
    std::uint32_t peerChannel,
    std::uint32_t peerKeyboardChannel,
    std::uint32_t settingsCounter,
    bool peerEnabled,
    bool localEnabled,
    const Bytes &bootstrapKeyId,
    const Bytes &bootstrapKey,
    const Bytes &kbdLinkTail,
    std::string *error)
{
    return makeDeviceDataPlaintextForInnerBody(
        makeSettingsBody(
            localHostName,
            localChannel,
            peerHostName,
            peerChannel,
            settingsCounter,
            peerEnabled,
            localEnabled,
            peerKeyboardChannel),
        localChannel,
        kSettingsInnerPad,
        kSettingsOuterPad,
        bootstrapKeyId,
        bootstrapKey,
        kbdLinkTail,
        error);
}

} // namespace logi::flow
