#include "flow/MarconiCrypto.h"
#include "flow/FlowProtocol.h"
#include "flow/CliCommon.h"
#include "flow/HidSwitch.h"
#include "flow/PeerState.h"
#include "flow/SocketUtil.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <net/if.h>
#include <netinet/in.h>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <thread>
#include <vector>

using namespace logi::flow;
using namespace logi::flow::cli;

namespace {

constexpr std::uint16_t kDiscoveryPort = 59870;
constexpr std::uint16_t kPeerDiscoveryPort = 59871;
constexpr std::uint16_t kTunnelPort = 59869;

struct Peer {
    std::string address;
    std::uint16_t port = 0;
    std::string hostName;
    std::string packetClass;
    std::string keyId;
    int packetSize = 0;
};

bool settingsPayloadHasEmptyFullRow(const Bytes &payload)
{
    if (payload.size() < 17)
        return false;

    int stringLengthBytes = 0;
    const auto layoutLength = readEncodedSizeT(payload, 16, &stringLengthBytes);
    const int rowsBaseOffset = 16 + stringLengthBytes + static_cast<int>(layoutLength);
    if (stringLengthBytes <= 0 || rowsBaseOffset < 0 || rowsBaseOffset >= static_cast<int>(payload.size()))
        return false;

    auto validChannel = [](std::uint32_t channel) {
        return channel <= 8 || channel == 0xffffffffu;
    };

    auto hostLooksReasonable = [&](int hostOffset, std::size_t hostLength) {
        if (hostLength == 0 || hostLength > 64 || hostOffset < 0 || hostOffset + static_cast<int>(hostLength) > static_cast<int>(payload.size()))
            return false;
        for (std::size_t i = 0; i < hostLength; ++i) {
            const unsigned char c = static_cast<unsigned char>(payload[static_cast<std::size_t>(hostOffset) + i]);
            if (!(std::isalnum(c) || c == '-' || c == '_' || c == '.'))
                return false;
        }
        return true;
    };

    auto skipFullRow = [&](int rowOffset, int *nextCursor) {
        if (!nextCursor || rowOffset + 9 > static_cast<int>(payload.size()))
            return false;
        const std::uint32_t channel = readU32BeAt(payload, rowOffset);
        const std::uint32_t keyboardChannel = readU32BeAt(payload, rowOffset + 4);
        if (!validChannel(channel) || !validChannel(keyboardChannel))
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
            *nextCursor = enabledOffset + 1;
            return true;
        }
        if (!hostLooksReasonable(hostOffset, hostLength))
            return false;
        *nextCursor = enabledOffset + 1;
        return true;
    };

    auto skipCompactZeroRow = [&](int rowOffset, int *nextCursor) {
        if (!nextCursor || rowOffset >= static_cast<int>(payload.size()))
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
        *nextCursor = enabledOffset + 1;
        return true;
    };

    auto skipCompactPeerRow = [&](int rowOffset, int *nextCursor) {
        if (!nextCursor || rowOffset + 5 > static_cast<int>(payload.size()))
            return false;
        const std::uint32_t channel = readU32BeAt(payload, rowOffset);
        if (!validChannel(channel))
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
        *nextCursor = enabledOffset + 1;
        return true;
    };

    constexpr int kMinCompactSettingsStateBlobLength = 20;
    constexpr int kMaxCompactSettingsStateBlobLength = 28;
    for (int blobLength = kMinCompactSettingsStateBlobLength;
         blobLength <= kMaxCompactSettingsStateBlobLength;
         ++blobLength) {
        int cursor = rowsBaseOffset + blobLength;
        while (cursor >= 0 && cursor < static_cast<int>(payload.size())) {
            int nextCursor = cursor;
            const bool fullRow = skipFullRow(cursor, &nextCursor);
            if (fullRow && readEncodedSizeT(payload, cursor + 8) == 0)
                return true;
            if (fullRow || skipCompactZeroRow(cursor, &nextCursor) || skipCompactPeerRow(cursor, &nextCursor)) {
                cursor = nextCursor;
                continue;
            }
            break;
        }
    }
    return false;
}

Bytes localSettingsKeyboardTail()
{
    return hexToBytes(
        "0000000000000000000000000000000000000000000000000000000000000000"
        "0000000000000000000000000000000000000000000000000000000000000000"
        "00000000"
        "80000000000000000000000000003a00");
}

std::string jsonEscape(std::string_view s)
{
    std::string out; out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) { char buf[7]; std::snprintf(buf, sizeof(buf), "\\u%04x", c); out += buf; }
            else out.push_back(static_cast<char>(c));
        }
    }
    return out;
}
std::string jq(std::string_view s) { return "\"" + jsonEscape(s) + "\""; }

bool rejectRemovedLocalChannel(const Args &args, std::ostream &err)
{
    if (!hasArg(args, "--local-channel")) return false;
    err << "--local-channel was removed; use --flow-channel for Flow peer identity, or hid-switch --channel for HID/Easy-Switch slot\n";
    return true;
}

void usage(std::ostream &out)
{
    out << "Usage:\n"
        << "  logi-flow-cli scan [--bind ADDR] [--broadcast ADDR] [--timeout-ms 3000] [--passive] [--json] [--debug]\n"
        << "  logi-flow-cli pair [--control-host ADDR] [--control-port 59900] [--timeout-ms 60000] [--no-block]\n"
        << "  logi-flow-cli serve-peer [--bind ADDR] [--peer ADDR] [--broadcast ADDR] [--local-hostname NAME] [--flow-channel N|auto] [--flow-device /dev/hidrawN] [--timeout-ms 120000] [--forever] [--control-port PORT] [--control-bind ADDR] [--state-file PATH] [--no-reconnect]\n"
        << "  logi-flow-cli daemon [--flow-channel N|auto] [serve-peer options...]  # serve-peer --forever --control-port 59900\n"
        << "  logi-flow-cli control [--host ADDR] [--port 59900] status|advertise|scan|switch|clipboard|unpair|disable|enable [--debug]\n"
        << "  logi-flow-cli hid-list [--json] [--timeout-ms 500]\n"
        << "  logi-flow-cli hid-switch [--channel 1..3|--host-index N] [--control-host ADDR] [--control-port 59900] [--timeout-ms 1000] [--dry-run]\n"
        << "  logi-flow-cli hid-switch --device /dev/hidrawN --device-idx N --feature-idx N [--channel 1..3|--host-index N] [--timeout-ms 150] [--dry-run]\n"
        << "  logi-flow-cli hid-switch --index N [--channel 1..3|--host-index N] [--timeout-ms 1000] [--dry-run]\n";
}

Bytes sendClipboardControlFrames(
    int sock,
    const Bytes &sessionKeyId,
    const Bytes &sessionKey,
    const std::string &localHostName,
    const Args &tokens,
    std::string *message)
{
    if (sock < 0 || sessionKeyId.empty() || sessionKey.empty())
        return Bytes("error no active Flow session\n");

    std::string hex = tokenValue(tokens, "hex");
    if (hex.empty()) hex = tokenValue(tokens, "data");
    if (!isHexString(hex))
        return Bytes("error clipboard requires even-length hex=<utf8-hex>\n");

    std::string format = tokenValue(tokens, "format");
    if (format.empty()) format = "text/plain";
    if (format.find(' ') != std::string::npos)
        return Bytes("error clipboard format must not contain spaces\n");

    std::uint32_t sequenceId = 1;
    if (const std::string seqValue = tokenValue(tokens, "seq"); !seqValue.empty()) {
        auto parsed = parseInt(seqValue);
        if (!parsed || *parsed < 0)
            return Bytes("error invalid clipboard seq\n");
        sequenceId = static_cast<std::uint32_t>(*parsed);
    }

    const Bytes data = hexToBytes(hex);
    std::string error;
    const Bytes updatePlain = makeGlobalClipboardPlaintext(
        localHostName,
        makeClipboardUpdateBody(sequenceId, {format}),
        kClipboardGlobalPad,
        &error);
    if (updatePlain.empty())
        return Bytes("error ClipboardUpdate build: " + error + "\n");
    const Bytes updateFrame = buildMarconiFrame(
        sessionKeyId, sessionKey, updatePlain, randomBytes(12, &error), &error);
    if (updateFrame.empty())
        return Bytes("error ClipboardUpdate encrypt: " + error + "\n");
    if (writeAll(sock, updateFrame) <= 0)
        return Bytes("error ClipboardUpdate write failed\n");

    const Bytes dataPlain = makeGlobalClipboardPlaintext(
        localHostName,
        makeFormatDataBody(sequenceId, format, data),
        kClipboardGlobalPad,
        &error);
    if (dataPlain.empty())
        return Bytes("error FormatData build: " + error + "\n");
    const Bytes dataFrame = buildMarconiFrame(
        sessionKeyId, sessionKey, dataPlain, randomBytes(12, &error), &error);
    if (dataFrame.empty())
        return Bytes("error FormatData encrypt: " + error + "\n");
    if (writeAll(sock, dataFrame) <= 0)
        return Bytes("error FormatData write failed\n");

    if (message)
        *message = "sent ClipboardUpdatePacket + FormatDataPacket seq=" + std::to_string(sequenceId)
            + " format=" + format + " bytes=" + std::to_string(data.size());
    return Bytes("ok " + (message ? *message : std::string("clipboard sent")) + "\n");
}

bool parseGlobalDataPayload(const Bytes &payload, std::string *innerClass, Bytes *innerPayload, std::string *ownerHostName = nullptr)
{
    int lengthSize = 0;
    const auto hostLength = readEncodedSizeT(payload, 0, &lengthSize);
    if (lengthSize <= 0 || hostLength > payload.size() || std::size_t(lengthSize) + hostLength > payload.size())
        return false;

    std::size_t cursor = std::size_t(lengthSize);
    if (ownerHostName)
        ownerHostName->assign(payload.data() + cursor, std::size_t(hostLength));
    cursor += std::size_t(hostLength);

    if (cursor + 3 > payload.size()
        || static_cast<unsigned char>(payload[cursor]) != 0x03
        || static_cast<unsigned char>(payload[cursor + 1]) != 0x03
        || static_cast<unsigned char>(payload[cursor + 2]) != 0x02)
        return false;
    cursor += 3;

    int objectSizeLength = 0;
    readEncodedSizeT(payload, static_cast<int>(cursor), &objectSizeLength);
    if (objectSizeLength <= 0 || cursor + std::size_t(objectSizeLength) > payload.size())
        return false;
    cursor += std::size_t(objectSizeLength);

    if (cursor >= payload.size() || static_cast<unsigned char>(payload[cursor]) != 0x01)
        return false;
    ++cursor;

    int innerLengthSize = 0;
    const auto innerLength = readEncodedSizeT(payload, static_cast<int>(cursor), &innerLengthSize);
    if (innerLengthSize <= 0 || cursor + std::size_t(innerLengthSize) > payload.size())
        return false;
    cursor += std::size_t(innerLengthSize);

    int allocatorLengthSize = 0;
    const auto allocatorLength = readEncodedSizeT(payload, static_cast<int>(cursor), &allocatorLengthSize);
    if (allocatorLengthSize <= 0 || cursor + std::size_t(allocatorLengthSize) > payload.size())
        return false;
    cursor += std::size_t(allocatorLengthSize);

    if (cursor + std::size_t(allocatorLength) > payload.size())
        return false;
    cursor += std::size_t(allocatorLength);

    if (cursor + std::size_t(innerLength) > payload.size())
        return false;

    const Bytes innerBody = payload.substr(cursor, std::size_t(innerLength));
    return parseFarsPacket(innerBody, innerClass, innerPayload);
}

std::vector<Peer> scanPeers(const std::string &bindAddress, const std::string &broadcastAddress, int timeoutMs, bool active, std::ostream &err)
{
    std::vector<Peer> peers; std::set<std::string> seen;
    const Bytes bootstrapKey = hexToBytes(kBootstrapKeyHex); const Bytes bootstrapKeyId = hexToBytes(kBootstrapKeyIdHex);
    int fd = createUdpBind(bindAddress, kDiscoveryPort, err, "discovery"); if (fd < 0) return peers;
    if (active) {
        std::string error; Bytes plaintext = buildDiscoveryPlaintext(1, &error); Bytes frame = buildMarconiFrame(bootstrapKeyId, bootstrapKey, plaintext, randomBytes(12, &error), &error);
        if (frame.empty()) err << "failed to build discovery packet: " << error << "\n";
        else for (int i=0;i<3;++i) writeUdpDatagram(frame, broadcastAddress, kDiscoveryPort);
    }
    const auto start = Clock::now();
    while (elapsedMs(start) < timeoutMs) {
        int remaining = std::max(50, timeoutMs - int(elapsedMs(start)));
        if (!fdReadable(fd, std::min(remaining, 250))) continue;
        UdpDatagram datagram;
        while (recvUdpDatagram(fd, &datagram)) {
            Frame frame; if (!parseMarconiFrame(datagram.data, &frame, nullptr)) continue;
            Bytes plaintext; if (!decryptAesGcm(frame, bootstrapKey, &plaintext, nullptr)) continue;
            std::string klass = packetClassName(plaintext); if (klass.empty()) continue;
            Peer peer{datagram.senderAddress, datagram.senderPort, extractPeerHostName(plaintext), klass, bytesToHex(frame.keyId), int(datagram.data.size())};
            std::string id = peer.address + "|" + peer.hostName + "|" + peer.packetClass; if (!seen.insert(id).second) continue; peers.push_back(std::move(peer));
        }
    }
    close(fd); return peers;
}

void printPeers(const std::vector<Peer> &peers, bool asJson, bool debug, std::ostream &out)
{
    if (asJson) {
        out << "[\n";
        for (std::size_t i=0;i<peers.size();++i) { const auto &p=peers[i]; out << "  {\"address\":" << jq(p.address) << ",\"port\":" << p.port << ",\"hostName\":" << jq(p.hostName) << ",\"packetClass\":" << jq(p.packetClass) << ",\"keyId\":" << jq(p.keyId) << ",\"packetSize\":" << p.packetSize << "}" << (i+1==peers.size()?"":",") << "\n"; }
        out << "]\n"; return;
    }
    for (const auto &p : peers) { out << p.address << ":" << p.port << " host=" << (p.hostName.empty()?"?":p.hostName); if (debug) out << " class=" << p.packetClass << " keyId=" << p.keyId.substr(0,8) << " size=" << p.packetSize; out << "\n"; }
}

int commandScan(const Args &args, std::ostream &out, std::ostream &err)
{
    std::string bindAddress = argValue(args, "--bind"); if (bindAddress.empty()) bindAddress = "0.0.0.0";
    std::string broadcastAddress = argValue(args, "--broadcast"); if (broadcastAddress.empty()) broadcastAddress = defaultIpv4BroadcastAddress(bindAddress);
    if (!validIpOrAny(bindAddress) || !validIpOrAny(broadcastAddress)) { err << "invalid --bind or --broadcast address\n"; return 2; }
    int timeoutMs = 3000; const auto timeoutValue = argValue(args, "--timeout-ms"); if (!timeoutValue.empty()) { auto v=parseInt(timeoutValue); if (!v) { err << "invalid --timeout-ms\n"; return 2; } timeoutMs=*v; }
    auto peers = scanPeers(bindAddress, broadcastAddress, timeoutMs, !hasArg(args, "--passive"), err); printPeers(peers, hasArg(args, "--json"), hasArg(args, "--debug"), out); err << "peers found: " << peers.size() << "\n"; return peers.empty()?1:0;
}

bool takeOneFrame(Bytes *buffer, Bytes *frameBytes)
{
    if (!buffer || !frameBytes || buffer->size() < 44) return false;
    Frame frame;
    if (!parseMarconiFrame(*buffer, &frame, nullptr)) {
        std::uint32_t frameLen = (std::uint32_t(u8((*buffer)[32]))<<24)|(std::uint32_t(u8((*buffer)[33]))<<16)|(std::uint32_t(u8((*buffer)[34]))<<8)|std::uint32_t(u8((*buffer)[35]));
        int total = int(frameLen) + 36; if (total <= 0 || int(buffer->size()) < total) return false; Bytes candidate = buffer->substr(0,total); if (!parseMarconiFrame(candidate, &frame, nullptr)) return false; *frameBytes = candidate; buffer->erase(0,total); return true;
    }
    int total = int(frame.frameLength) + 36; if (int(buffer->size()) < total) return false; *frameBytes = buffer->substr(0,total); buffer->erase(0,total); return true;
}

int commandControl(const Args &args, std::ostream &out, std::ostream &err);
int commandServePeer(const Args &args, std::ostream &out, std::ostream &err);

int commandPair(const Args &args, std::ostream &out, std::ostream &err)
{
    if (rejectRemovedLocalChannel(args, err))
        return 2;

    if (hasArg(args, "--legacy-client") || hasArg(args, "--client")) {
        err << "pair --legacy-client was removed; pair now requires the daemon/control socket workflow\n";
        return 2;
    }

    for (std::string_view option : {
             "--flow-channel",
             "--bind",
             "--peer",
             "--host",
             "--broadcast",
             "--local-hostname",
             "--forever",
         }) {
        if (hasArg(args, std::string(option))) {
            err << "pair requires the daemon to already be running; configure " << option
                << " on logi-flow-cli daemon, then run pair to trigger daemon advertising\n";
            return 2;
        }
    }

    int timeoutMs = 60000;
    const auto timeoutValue = argValue(args, "--timeout-ms");
    if (!timeoutValue.empty()) {
        const auto parsedTimeout = parseInt(timeoutValue);
        if (!parsedTimeout || *parsedTimeout <= 0 || *parsedTimeout > 600000) {
            err << "invalid --timeout-ms; use 1..600000\n";
            return 2;
        }
        timeoutMs = *parsedTimeout;
    }

    Args controlArgs;
    const auto controlHost = argValue(args, "--control-host");
    if (!controlHost.empty()) {
        controlArgs.push_back("--host");
        controlArgs.push_back(controlHost);
    }

    const auto controlPort = argValue(args, "--control-port");
    if (!controlPort.empty()) {
        controlArgs.push_back("--port");
        controlArgs.push_back(controlPort);
    }

    controlArgs.push_back("advertise");
    controlArgs.push_back("--ms");
    controlArgs.push_back(std::to_string(timeoutMs));
    if (hasArg(args, "--no-block"))
        controlArgs.push_back("--no-block");

    out << "pair requires running daemon; requesting advertise timeoutMs=" << timeoutMs
        << (hasArg(args, "--no-block") ? " no-block" : "") << "\n";
    out.flush();

    const int result = commandControl(controlArgs, out, err);
    if (result != 0) {
        err << "pair failed: daemon control socket is not available; start logi-flow-cli daemon first\n";
    }
    return result;
}

std::string peersControlReply(const std::vector<Peer> &peers, bool debug)
{
    std::ostringstream reply;
    reply << "ok peers=" << peers.size() << "\n";

    for (const Peer &peer : peers) {
        reply << peer.address << ":" << peer.port
              << " host=" << (peer.hostName.empty() ? "?" : peer.hostName);
        if (debug) {
            reply << " class=" << peer.packetClass
                  << " keyId=" << peer.keyId.substr(0, 8)
                  << " size=" << peer.packetSize;
        }
        reply << "\n";
    }

    return reply.str();
}

int commandServePeer(const Args &args, std::ostream &out, std::ostream &err)
{
    if (hasArg(args, "--help") || hasArg(args, "-h")) { usage(out); return 0; }
    if (rejectRemovedLocalChannel(args, err)) return 2;
    std::string bindAddress = argValue(args,"--bind"); if (bindAddress.empty()) bindAddress="0.0.0.0";
    const std::string peerAddress = argValue(args,"--peer");
    std::string broadcastAddress = argValue(args,"--broadcast"); if (broadcastAddress.empty()) broadcastAddress=defaultIpv4BroadcastAddress(bindAddress);
    if (!validIpOrAny(bindAddress) || (!peerAddress.empty()&&!validIpOrAny(peerAddress)) || !validIpOrAny(broadcastAddress)) { err << "invalid --bind, --peer, or --broadcast address\n"; return 2; }
    int timeoutMs=120000; const auto timeoutValue=argValue(args,"--timeout-ms"); if(!timeoutValue.empty()){ auto v=parseInt(timeoutValue); if(!v||*v<1000){err<<"invalid --timeout-ms\n";return 2;} timeoutMs=*v; }
    bool runForever=hasArg(args,"--forever");
    std::string stateFile=argValue(args,"--state-file"); if(stateFile.empty()) stateFile=defaultPeerStateFilePath();
    const std::string flowDevicePath=argValue(args,"--flow-device").empty()?argValue(args,"--device"):argValue(args,"--flow-device");
    if(!flowDevicePath.empty()){
        if(flowDevicePath.rfind("/dev/hidraw",0)!=0){ err<<"invalid --flow-device; use /dev/hidrawN\n"; return 2; }
        setenv("LOGI_FLOW_DEVICE", flowDevicePath.c_str(), 1);
    }
    PersistedPeerState peerState=loadPeerState(stateFile);
    std::uint64_t peerFlowSeq = 0;
    std::uint32_t peerFlowDirection = 0;
    float peerFlowPos = 0.0f;
    bool peerFlowSeen = false;
    std::string localHostName=argValue(args,"--local-hostname"); if(localHostName.empty()&&peerState.valid&&!peerState.localHostName.empty()) localHostName=peerState.localHostName; if(localHostName.empty()) localHostName=systemHostName();
    const std::string flowChannelArg=flowChannelValue(args); bool autoFlowChannel=hasArg(args,"--auto-flow-channel")||flowChannelArg.empty()||flowChannelArg=="auto"; int localChannel=-1; bool flowChannelFromHid=false;
    if(!autoFlowChannel){ auto v=parseInt(flowChannelArg); if(!v||*v<0||*v>255){err<<"invalid --flow-channel; use N or auto\n";return 2;} localChannel=*v; }
    else {
        if(!flowDevicePath.empty()){
            std::string hidMessage;
            if(auto inferred=inferFlowChannelFromHidDevice(flowDevicePath, 1000, &err, &hidMessage)){
                localChannel=*inferred;
                flowChannelFromHid=true;
                out<<"auto-flow: selected "<<hidMessage<<"\n";
            } else {
                out<<"auto-flow: "<<hidMessage<<"; falling back to saved state/LAN scan\n";
            }
        }
        if(localChannel<0 && peerState.valid) localChannel=int(peerState.localChannel);
    }
    int controlPort=0; const auto controlPortValue=argValue(args,"--control-port"); if(!controlPortValue.empty()){ auto v=parseInt(controlPortValue); if(!v||*v<=0||*v>65535){err<<"invalid --control-port\n";return 2;} controlPort=*v; }
    std::string controlBindAddress=argValue(args,"--control-bind"); if(controlBindAddress.empty()) controlBindAddress="127.0.0.1"; if(controlPort>0&&!validIpOrAny(controlBindAddress)){err<<"invalid --control-bind address\n";return 2;}
    bool manualAdvertise=hasArg(args,"--manual-advertise");
    bool reconnectEnabled=!hasArg(args,"--no-reconnect")&&peerState.valid;
    const Bytes bootstrapKey=hexToBytes(kBootstrapKeyHex), bootstrapKeyId=hexToBytes(kBootstrapKeyIdHex); std::string error;
    int serverFd=createTcpServer(bindAddress,kTunnelPort,err,"Flow TCP"); if(serverFd<0) return 1;
    bool controlEnabled=controlPort>0; int controlFd=-1; if(controlEnabled){ controlFd=createTcpServer(controlBindAddress,controlPort,err,"control"); if(controlFd<0){close(serverFd);return 1;} }
    int udpFd=createUdpBind(bindAddress,kDiscoveryPort,err,"discovery",true); int udpPeerFd=createUdpBind(bindAddress,kPeerDiscoveryPort,err,"peer discovery",true);
    const auto localIps=localIpv4Addresses(false);
    auto isSelfUdpAddress=[&](const std::string &address){ return localIps.contains(address); };
    out << (manualAdvertise?"listening as ":"advertising/listening as ") << localHostName << " flowChannel=" << (autoFlowChannel?(localChannel>=0?std::to_string(localChannel):"auto"):std::to_string(localChannel)) << " tcp=" << bindAddress << ":" << kTunnelPort << " broadcast=" << broadcastAddress << (runForever?" forever":"") << (controlEnabled?" control="+controlBindAddress+":"+std::to_string(controlPort):"") << (flowDevicePath.empty()?"":" flowDevice="+flowDevicePath) << (manualAdvertise?" manual-advertise":"") << (reconnectEnabled?" reconnect="+peerState.peerHostName+"@"+peerState.peerAddress:"") << "\n";
    out.flush();
    const auto daemonStart=Clock::now(); const std::int64_t advertiseForever=std::numeric_limits<std::int64_t>::max(); std::int64_t advertiseUntilMs=manualAdvertise?0:advertiseForever; std::set<std::string> pingedBeaconSources;
    auto advertisingActive=[&](){ return advertiseUntilMs==advertiseForever || elapsedMs(daemonStart)<advertiseUntilMs; };
    auto advertiseRemainingMs=[&](){ if(advertiseUntilMs==advertiseForever) return std::int64_t(-1); return std::max<std::int64_t>(0, advertiseUntilMs-elapsedMs(daemonStart)); };
    std::string pendingOutboundPeer;
    bool queuedSavedPeerOutbound = false;
    std::int64_t lastSavedPeerOutboundMs = -30000;
    std::set<std::uint32_t> occupiedChannels;
    if(autoFlowChannel && !flowChannelFromHid && localChannel<0){
        out<<"auto-flow: scanning for 10s to detect occupied channels...\n"; out.flush();
        auto scanSt=Clock::now();
        while(elapsedMs(scanSt)<10000){
            for(auto [fd,rxPort]: {std::pair<int,std::uint16_t>{udpFd,kDiscoveryPort}, {udpPeerFd,kPeerDiscoveryPort}}){
                if(fd<0) continue;
                UdpDatagram dg;
                while(recvUdpDatagram(fd,&dg)){
                    if(dg.senderAddress.empty()||isSelfUdpAddress(dg.senderAddress)) continue;
                    Frame frame; if(!parseMarconiFrame(dg.data,&frame,nullptr)) continue;
                    Bytes pt; if(!decryptAesGcm(frame,bootstrapKey,&pt,nullptr)) continue;
                    int off=plaintextPacketOffset(pt); Bytes body=off>=0?pt.substr(off):pt;
                    std::string cls; Bytes pay; parseFarsPacket(body,&cls,&pay);
                    auto ch=extractDiscoveryFlowChannel(pay);
                    if(ch){ occupiedChannels.insert(*ch); out<<"  startup scan: "<<dg.senderAddress<<" flowChannel="<<*ch<<" ("<<cls<<")\n"; }
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        out<<"auto-flow: occupied channels: ";
        for(auto c:occupiedChannels) out<<c<<" ";
        if(localChannel<0 && !occupiedChannels.empty()){
            std::uint32_t preferred=nextFlowChannel(*occupiedChannels.begin());
            if(occupiedChannels.count(preferred)){
                for(int i=0;i<3;++i){
                    std::uint32_t candidate=nextFlowChannel(preferred+i>3?preferred+i-3:preferred+i);
                    if(!occupiedChannels.count(candidate)){ preferred=candidate; break; }
                }
            }
            localChannel=int(preferred);
        }
        if(localChannel<0) localChannel=2;
        if(localChannel>=0 && occupiedChannels.count(std::uint32_t(localChannel))){
            int old=localChannel;
            for(int i=0;i<3;++i){
                std::uint32_t candidate=nextFlowChannel(std::uint32_t(localChannel+i>3?localChannel+i-3:localChannel+i));
                if(!occupiedChannels.count(candidate)){ localChannel=int(candidate); break; }
            }
            if(localChannel==old) localChannel=int(nextFlowChannel(std::uint32_t(localChannel)));
        }
        out<<"\nauto-flow: selected flowChannel="<<localChannel<<"\n"; out.flush();
    } else if(autoFlowChannel && !flowChannelFromHid && localChannel>=0) {
        out<<"auto-flow: using saved flowChannel="<<localChannel<<"; skipping startup scan\n"; out.flush();
    }
    auto encryptUdp=[&](const Bytes &plain){ return buildMarconiFrame(bootstrapKeyId, bootstrapKey, plain, randomBytes(12,&error), &error); };
    auto sendDiscoveryTo=[&](const std::string &address, std::uint16_t port=kDiscoveryPort, std::uint8_t presenceFlag=0, int randomLength=95){ if(localChannel<0)return; writeUdpDatagram(encryptUdp(buildDiscoveryPlaintext(std::uint32_t(localChannel), &error, presenceFlag, randomLength)), address, port); };
    auto sendBeaconTo=[&](const std::string &address, std::uint16_t port=kDiscoveryPort, std::uint8_t presenceFlag=0, int randomLength=79, const Bytes &tail=hexToBytes("e9de")){ if(localChannel<0)return; writeUdpDatagram(encryptUdp(wrapPlaintext(buildBeaconBody(localHostName,std::uint32_t(localChannel),presenceFlag,tail),randomLength,&error)), address, port); };
    auto sendPingTo=[&](const std::string &address, std::uint16_t port=kDiscoveryPort, std::uint8_t presenceFlag=0, int randomLength=80){ if(localChannel<0)return; writeUdpDatagram(encryptUdp(wrapPlaintext(buildPingBody(localHostName,std::uint32_t(localChannel),presenceFlag),randomLength,&error)), address, port); };
    auto sendBroadcastPresenceTo=[&](const std::string &address, std::uint16_t port=kDiscoveryPort){ sendDiscoveryTo(address,port,1,95); sendBeaconTo(address,port,1,79,hexToBytes("e9de")); };
    auto sendDiscoveryReplyTo=[&](const std::string &address, std::uint16_t rxPort){
        if(localChannel<0)return;
        if(rxPort==kPeerDiscoveryPort){
            // Official clients only answer directed discovery with Beacon/Ping on 59871.
            sendBeaconTo(address,kPeerDiscoveryPort,1,40,hexToBytes("e9df"));
            sendPingTo(address,kPeerDiscoveryPort,1,62);
            return;
        }
        // When a peer searches by broadcast, answer like Windows: broadcast our
        // Beacon on 59870 and unicast Ping to the peer on 59870.
        sendBeaconTo(broadcastAddress,kDiscoveryPort,1,44,hexToBytes("e9de"));
        sendPingTo(address,kDiscoveryPort,1,38);
    };
    auto pairedReconnectActive=[&](){ return reconnectEnabled&&peerState.valid&&!peerState.peerAddress.empty()&&localChannel>=0; };
    auto discoveryLooksLikeSavedPeer=[&](const std::string &address, const std::optional<std::uint32_t> &channel){
        if (!reconnectEnabled || !peerState.valid || address.empty()) return false;
        if (address == peerState.peerAddress) return true;
        return channel && *channel == peerState.peerChannel;
    };
    auto refreshPeerAddressFromDiscovery=[&](const std::string &address, const std::optional<std::uint32_t> &channel, const char *source){
        if (!discoveryLooksLikeSavedPeer(address, channel)) return false;
        if (peerState.peerAddress != address) {
            out << "peer discovery moved " << peerState.peerHostName << " from " << peerState.peerAddress
                << " to " << address << " via " << source;
            if (channel) out << " flowChannel=" << *channel;
            out << "\n";
            peerState.peerAddress = address;
            savePeerState(stateFile, peerState);
        }
        (void)source;
        return true;
    };
    auto shouldAnswerDiscovery=[&](const std::string &address, const std::optional<std::uint32_t> &channel=std::optional<std::uint32_t>()){
        return advertisingActive() || discoveryLooksLikeSavedPeer(address, channel);
    };
    auto queueSavedPeerOutbound=[&](const std::string &address, const std::optional<std::uint32_t> &channel, const char *source){
        if (queuedSavedPeerOutbound || !pendingOutboundPeer.empty()) return;
        if (!discoveryLooksLikeSavedPeer(address, channel)) return;
        if (elapsedMs(daemonStart) - lastSavedPeerOutboundMs < 5000) return;
        pendingOutboundPeer = address;
        queuedSavedPeerOutbound = true;
        out << "queued guarded outbound to " << address << " after " << source << "\n";
    };
    auto sendPresence=[&](){ if(advertisingActive()){ if(!peerAddress.empty()) sendBroadcastPresenceTo(peerAddress); sendBroadcastPresenceTo(broadcastAddress); } };
    auto notePeerInitiateFlow = [&](const Bytes &innerPayload, const char *prefix) {
        if (innerPayload.size() < 8) {
            out << prefix << " InitiateFlowPacket malformed payload=" << bytesToHex(innerPayload) << "\n";
            return;
        }
        peerFlowDirection = readU32BeAt(innerPayload, 0);
        peerFlowPos = std::clamp(std::bit_cast<float>(readU32BeAt(innerPayload, 4)), 0.0f, 1.0f);
        peerFlowSeen = true;
        ++peerFlowSeq;
        out << prefix << " InitiateFlowPacket direction=" << peerFlowDirection
            << " pos=" << fmtFloat(peerFlowPos, 6) << " seq=" << peerFlowSeq << "\n";
    };
    std::optional<std::uint32_t> lastHidSwitchTarget;
    Clock::time_point lastHidSwitchAt = Clock::now() - std::chrono::milliseconds(10000);
    std::mutex asyncHidLogMutex;
    auto hidHostIndexForSetCurrentHost = [&](std::uint32_t remoteFlowChannel, bool switchToPeerSlot) {
        // Flow channel follows the zero-based Easy-Switch host index directly.
        if (peerState.valid && remoteFlowChannel == peerState.peerChannel) {
            if (!switchToPeerSlot)
                return std::clamp(peerState.localChannel, 0u, 2u);
            return std::clamp(peerState.peerChannel, 0u, 2u);
        }
        return std::clamp(remoteFlowChannel, 0u, 2u);
    };
    auto switchLocalHidFromSetCurrentHost = [&](const Bytes &innerPayload, const char *prefix, bool switchToPeerSlot) {
        if (innerPayload.size() < 4) {
            out << prefix << " SetCurrentHost malformed payload=" << bytesToHex(innerPayload) << "\n";
            return;
        }
        const std::uint32_t remoteFlowChannel = readU32BeAt(innerPayload, 0);
        const std::uint32_t hidHostIndex = hidHostIndexForSetCurrentHost(remoteFlowChannel, switchToPeerSlot);
        const std::uint32_t easySwitchChannel = hidHostIndex + 1;
        const auto now = Clock::now();
        if (lastHidSwitchTarget && *lastHidSwitchTarget == hidHostIndex && elapsedMs(lastHidSwitchAt) < 10000) {
            out << prefix << " SetCurrentHost targetFlowChannel=" << remoteFlowChannel
                << " -> hostIndex=" << hidHostIndex << " easySwitchChannel=" << easySwitchChannel
                << " skipped duplicate HID ChangeHost\n";
            return;
        }
        lastHidSwitchTarget = hidHostIndex;
        lastHidSwitchAt = now;
        const std::string prefixText(prefix ? prefix : "peer");
        out << prefixText << " SetCurrentHost targetFlowChannel=" << remoteFlowChannel
            << " -> hostIndex=" << hidHostIndex << " easySwitchChannel=" << easySwitchChannel
            << " queued async HID ChangeHost\n";
        out.flush();
        std::thread([hidHostIndex, easySwitchChannel, remoteFlowChannel, prefixText, &out, &asyncHidLogMutex]() {
            std::vector<std::string> paths;
            std::vector<std::string> receiverFallback;
            for (const auto &device : enumerateHidrawDevices()) {
                if (!device.isLogitech)
                    continue;
                if (containsCi(device.hidName, "Receiver"))
                    receiverFallback.push_back(device.path);
                else
                    paths.push_back(device.path);
            }
            if (paths.empty())
                paths = receiverFallback;
            if (paths.empty()) {
                std::lock_guard<std::mutex> lock(asyncHidLogMutex);
                out << prefixText << " async HID ChangeHost targetFlowChannel=" << remoteFlowChannel
                    << " -> hostIndex=" << hidHostIndex << " easySwitchChannel=" << easySwitchChannel
                    << " error no Logitech HID paths found\n";
                out.flush();
                return;
            }

            std::vector<std::thread> workers;
            workers.reserve(paths.size());
            for (const auto &path : paths) {
                workers.emplace_back([hidHostIndex, easySwitchChannel, remoteFlowChannel, prefixText, path, &out, &asyncHidLogMutex]() {
                    HidSwitchResult hid = logi::flow::cli::switchDiscoveredHidToHostIndex(hidHostIndex, std::optional<int>(), 350, false, nullptr, path);
                    std::lock_guard<std::mutex> lock(asyncHidLogMutex);
                    out << prefixText << " async HID ChangeHost targetFlowChannel=" << remoteFlowChannel
                        << " path=" << path << " -> hostIndex=" << hidHostIndex
                        << " easySwitchChannel=" << easySwitchChannel << " "
                        << (hid.ok ? "ok " : "error ") << hid.message << "\n";
                    out.flush();
                });
            }
            for (auto &worker : workers)
                worker.detach();
        }).detach();
    };
    auto drainDiscovery=[&](){ bool saw=false; for(auto [fd,rxPort]: {std::pair<int,std::uint16_t>{udpFd,kDiscoveryPort}, {udpPeerFd,kPeerDiscoveryPort}}){ if(fd<0) continue; UdpDatagram dg; while(recvUdpDatagram(fd,&dg)){ if(dg.senderAddress.empty()||isSelfUdpAddress(dg.senderAddress)) continue; std::string udpClass; std::optional<std::uint32_t> senderFlowChannel; Frame udpFrame; Bytes udpPlaintext; Bytes udpPayload; if(parseMarconiFrame(dg.data,&udpFrame,nullptr)&&udpFrame.keyId==bootstrapKeyId&&decryptAesGcm(udpFrame,bootstrapKey,&udpPlaintext,nullptr)){ int offset=plaintextPacketOffset(udpPlaintext); Bytes body=offset>=0?udpPlaintext.substr(offset):udpPlaintext; parseFarsPacket(body,&udpClass,&udpPayload); if(udpClass=="InitiateDiscoveryPacket"){ senderFlowChannel=extractDiscoveryFlowChannel(udpPayload); if(senderFlowChannel){ occupiedChannels.insert(*senderFlowChannel); udpClass += " senderFlowChannel=" + std::to_string(*senderFlowChannel); } if(autoFlowChannel&&localChannel<0&&senderFlowChannel){ localChannel=int(nextFlowChannel(*senderFlowChannel)); out << "auto selected flowChannel=" << localChannel << " from senderFlowChannel=" << *senderFlowChannel << "\n"; } } }
            if(startsWith(udpClass,"InitiateDiscoveryPacket")){
                saw=true;
                std::string src=dg.senderAddress+":"+std::to_string(dg.senderPort);
                out<<"udp "<<udpClass<<" on :"<<rxPort<<" from "<<src<<"\n";
                if(shouldAnswerDiscovery(dg.senderAddress,senderFlowChannel)){
                    sendDiscoveryReplyTo(dg.senderAddress,rxPort);
                    out<<"sent discovery reply to "<<dg.senderAddress<<" via "<<(rxPort==kPeerDiscoveryPort?"directed 59871":"broadcast/ping 59870")<<"\n";
                    refreshPeerAddressFromDiscovery(dg.senderAddress,senderFlowChannel,"discovery");
                    queueSavedPeerOutbound(dg.senderAddress,senderFlowChannel,"discovery");
                }
            }
            else if(udpClass=="BeaconPacket"){
                saw=true;
                std::string src=dg.senderAddress;
                auto beaconCh=extractDiscoveryFlowChannel(udpPayload);
                out<<"udp BeaconPacket on :"<<rxPort<<" from "<<src<<(beaconCh?" flowChannel="+std::to_string(*beaconCh):"")<<"\n";
                if(beaconCh){
                    occupiedChannels.insert(*beaconCh);
                    if(autoFlowChannel&&!flowChannelFromHid&&!peerState.valid&&std::uint32_t(localChannel)==*beaconCh&&src!=peerState.peerAddress&&src!=peerAddress){
                        int old=localChannel;
                        for(int i=1;i<=3;++i){ std::uint32_t cand=nextFlowChannel(std::uint32_t(old+i-1>3?std::uint32_t(old+i-1-3):std::uint32_t(old+i-1))); if(!occupiedChannels.count(cand)){ localChannel=int(cand); break; } }
                        if(localChannel!=old){ out<<"beacon conflict: "<<src<<" on flowChannel="<<*beaconCh<<" bumped us from "<<old<<" to "<<localChannel<<"\n"; peerState.localChannel=std::uint32_t(localChannel); if(peerState.valid) savePeerState(stateFile,peerState); out.flush(); }
                    }
                }
                if(shouldAnswerDiscovery(dg.senderAddress,beaconCh)){
                    sendDiscoveryReplyTo(dg.senderAddress,rxPort);
                    out<<"sent beacon reply to "<<dg.senderAddress<<" via "<<(rxPort==kPeerDiscoveryPort?"directed 59871":"broadcast/ping 59870")<<"\n";
                    refreshPeerAddressFromDiscovery(dg.senderAddress,beaconCh,"beacon");
                    queueSavedPeerOutbound(dg.senderAddress,beaconCh,"beacon");
                }
            }
        }} if(saw) out.flush(); };
    auto scanFromDaemon=[&](int scanMs,bool active){ std::vector<Peer> peers; std::set<std::string> seen; if(active){ Bytes frame=encryptUdp(buildDiscoveryPlaintext(localChannel>=0?std::uint32_t(localChannel):1u,&error)); if(!frame.empty()) for(int i=0;i<3;++i){ writeUdpDatagram(frame,broadcastAddress,kDiscoveryPort); if(!peerAddress.empty()) writeUdpDatagram(frame,peerAddress,kDiscoveryPort); } } auto st=Clock::now(); while(elapsedMs(st)<scanMs){ int wait=std::min(250,std::max(50,scanMs-int(elapsedMs(st)))); if(udpFd>=0&&!fdReadable(udpFd,wait)) continue; UdpDatagram dg; while(udpFd>=0&&recvUdpDatagram(udpFd,&dg)){ if(dg.senderAddress.empty()||isSelfUdpAddress(dg.senderAddress)) continue; Frame frame; if(!parseMarconiFrame(dg.data,&frame,nullptr))continue; Bytes plaintext; if(!decryptAesGcm(frame,bootstrapKey,&plaintext,nullptr))continue; std::string klass=packetClassName(plaintext); if(klass.empty())continue; if(klass=="InitiateDiscoveryPacket"&&advertisingActive()){ int offset=plaintextPacketOffset(plaintext); Bytes body=offset>=0?plaintext.substr(offset):plaintext; Bytes payload; std::string ignored; parseFarsPacket(body,&ignored,&payload); if(autoFlowChannel&&localChannel<0) if(auto ch=extractDiscoveryFlowChannel(payload)) localChannel=int(nextFlowChannel(*ch)); continue; } Peer peer{dg.senderAddress,dg.senderPort,extractPeerHostName(plaintext),klass,bytesToHex(frame.keyId),int(dg.data.size())}; std::string id=peer.address+"|"+peer.hostName+"|"+peer.packetClass; if(seen.insert(id).second) peers.push_back(peer); }} return peers; };

    auto handleServerControl=[&](const Args &tokens,bool isConnected,const std::string &peerHostName,bool peerChannelKnown,std::uint32_t peerChannel,int sessionFrames,const Bytes &sessionKeyId,auto sendSwitch)->Bytes{
        if(tokens.empty()||tokens[0]=="status"){ std::ostringstream r; r<<"ok connected="<<(isConnected?1:0)<<" advertising="<<(advertisingActive()?1:0)<<" advertiseRemainingMs="<<advertiseRemainingMs()<<" peer="<<peerHostName<<" peerChannel="<<(peerChannelKnown?std::to_string(peerChannel):"unknown")<<" enabled="<<(peerState.enabled?"true":"false")<<" flowChannel="<<localChannel<<" sessionFrames="<<sessionFrames<<" sessionKeyId="<<bytesToHex(left(sessionKeyId,8)); if(peerFlowSeen) r<<" peerFlowSeq="<<peerFlowSeq<<" peerFlowDirection="<<peerFlowDirection<<" peerFlowPos="<<fmtFloat(peerFlowPos,6); r<<"\n"; return r.str(); }
        if(tokens[0]=="advertise"){ std::string secondsValue=tokenValue(tokens,"seconds"), msValue=tokenValue(tokens,"ms"); if(std::find(tokens.begin(),tokens.end(),"stop")!=tokens.end()){ advertiseUntilMs=0; pingedBeaconSources.clear(); return "ok advertising=0 advertiseRemainingMs=0\n"; } int durationMs=30000; bool valueOk=true; if(!msValue.empty()){auto v=parseInt(msValue); valueOk=bool(v); if(v)durationMs=*v;} else if(!secondsValue.empty()){auto v=parseDouble(secondsValue); valueOk=bool(v); if(v)durationMs=int(*v*1000.0);} if(!valueOk||durationMs<=0||durationMs>600000) return "error invalid advertise duration; use seconds/ms up to 600s\n"; advertiseUntilMs=elapsedMs(daemonStart)+durationMs; pingedBeaconSources.clear(); sendPresence(); return "ok advertising=1 advertiseRemainingMs="+std::to_string(advertiseRemainingMs())+"\n"; }
        if(tokens[0]=="scan"){ std::string secondsValue=tokenValue(tokens,"seconds"), timeoutValue=tokenValue(tokens,"timeout-ms"); int scanMs=3000; bool ok=true; if(!timeoutValue.empty()){auto v=parseInt(timeoutValue); ok=bool(v); if(v)scanMs=*v;} else if(!secondsValue.empty()){auto v=parseDouble(secondsValue); ok=bool(v); if(v)scanMs=int(*v*1000.0);} if(!ok||scanMs<=0||scanMs>30000) return "error invalid scan duration; use seconds/timeout-ms up to 30s\n"; return peersControlReply(scanFromDaemon(scanMs,std::find(tokens.begin(),tokens.end(),"passive")==tokens.end()), std::find(tokens.begin(),tokens.end(),"debug")!=tokens.end()); }
        if(tokens[0]=="unpair"){ peerState.valid=false; peerState.enabled=true; reconnectEnabled=false; if(std::filesystem::exists(stateFile)) std::filesystem::remove(stateFile); out<<"control unpair: deleted peer state "<<stateFile<<"\n"; return Bytes("defer:unpair\n"); }
        if(tokens[0]=="disable") return Bytes("defer:disable\n");
        if(tokens[0]=="enable") return Bytes("defer:enable\n");
        if(tokens[0]=="clipboard" || tokens[0]=="clip") return Bytes("defer:clipboard\n");
        if (tokens[0] == "switch")
            return sendSwitch();
        return "error unknown command; use status, advertise, scan, switch, clipboard, unpair, disable, or enable\n";
    };

    // Shared outbound state populated by runOutboundHandshake, read by processPreSessionControl
    bool outSessionActive=false; std::string outPeerHostName; bool outPeerChannelKnown=false; std::uint32_t outPeerChannelSt=0; std::uint32_t outLastSettingsCounterSt=0; int outSessionFrames=0; Bytes outSessionKeyId; Bytes outSessionKey; int outSessionSockFd=-1;

    auto processPreSessionControl=[&](){ if(!controlEnabled) return; int client=acceptPending(controlFd); if(client<0) return; if(fdReadable(client,2000)){ char buf[4096]; ssize_t n=recv(client,buf,sizeof(buf),0); std::string req=n>0?trim(std::string(buf,n)):""; Args tokens=splitWhitespace(req); Bytes reply=handleServerControl(tokens,outSessionActive,outPeerHostName,outPeerChannelKnown,outPeerChannelSt,outSessionFrames,outSessionKeyId,[&](){ std::string directionValue=tokenValue(tokens,"direction"),posValue=tokenValue(tokens,"pos"),countValue=tokenValue(tokens,"count"); std::uint32_t direction=0; auto posParsed=posValue.empty()?std::optional<double>(0.55):parseDouble(posValue); auto countParsed=countValue.empty()?std::optional<int>(4):parseInt(countValue); if(directionValue.empty()||!parseDirectionValue(directionValue,&direction)) return Bytes("error invalid direction; use 0|1|forward|reverse|left|right\n"); if(!posParsed||*posParsed<0.0||*posParsed>1.0) return Bytes("error invalid pos; use 0.0..1.0\n"); if(!countParsed||*countParsed<=0||*countParsed>10) return Bytes("error invalid count; use 1..10\n"); if(outSessionSockFd<0||outSessionKeyId.empty()||outSessionKey.empty()) return Bytes("error no active Flow session\n"); int count=std::clamp(*countParsed,1,10); bool reverseShape=direction==0; std::string error2; for(int i=0;i<count;++i){ Bytes plain=makeInitiateFlowDeviceDataPlaintext(std::uint32_t(localChannel),direction,float(*posParsed),reverseShape?kInitiateFlowReverseInnerPad:kInitiateFlowForwardInnerPad,reverseShape?kInitiateFlowReverseOuterPad:kInitiateFlowForwardOuterPad,bootstrapKeyId,bootstrapKey,&error2); if(plain.empty()) return Bytes("error InitiateFlow build: "+error2+"\n"); Bytes frame=buildMarconiFrame(outSessionKeyId,outSessionKey,plain,randomBytes(12,&error2),&error2); if(frame.empty()) return Bytes("error InitiateFlow encrypt: "+error2+"\n"); writeAll(outSessionSockFd,frame); } std::string msg="sent InitiateFlowPacket direction="+std::to_string(direction)+" pos="+fmtFloat(*posParsed)+" count="+std::to_string(count); out<<"control "<<msg<<"; waiting for peer SetCurrentHost\n"; return Bytes("ok "+msg+"; waiting for peer SetCurrentHost\n"); }); std::string replyStr(reply.begin(),reply.end()); if(startsWith(replyStr,"defer:unpair")) reply=Bytes("ok unpaired\n"); else if(startsWith(replyStr,"defer:disable")||startsWith(replyStr,"defer:enable")){ bool enable=startsWith(replyStr,"defer:enable"); std::string counterValue=tokenValue(tokens,"counter"); auto counterParsed=counterValue.empty()?std::optional<int>():parseInt(counterValue); if(!outSessionActive||!outPeerChannelKnown||outSessionSockFd<0||outSessionKeyId.empty()||outSessionKey.empty()) reply=Bytes("error no active outbound Flow session with known peer\n"); else if(!counterParsed&&outLastSettingsCounterSt==0) reply=Bytes("error outbound settings counter unknown; pass counter=N\n"); else { std::uint32_t responseCounter=counterParsed?std::uint32_t(*counterParsed):outLastSettingsCounterSt+1; peerState.enabled=enable; savePeerState(stateFile,peerState); std::string errStr; Bytes plain=makeSettingsDeviceDataPlaintext(localHostName,std::uint32_t(localChannel),outPeerHostName,outPeerChannelSt,responseCounter,enable,true,bootstrapKeyId,bootstrapKey,&errStr); if(plain.empty()) reply=Bytes("error SettingsPacket build failed: "+errStr+"\n"); else { Bytes frame=buildMarconiFrame(outSessionKeyId,outSessionKey,plain,randomBytes(12,&errStr),&errStr); if(frame.empty()) reply=Bytes("error SettingsPacket encrypt failed: "+errStr+"\n"); else { writeAll(outSessionSockFd,frame); outLastSettingsCounterSt=responseCounter; out<<"control outbound "<<(enable?"enable":"disable")<<": sent SettingsPacket x1 counter="<<responseCounter<<"\n"; reply=Bytes(std::string("ok ")+(enable?"enabled":"disabled")+" peer="+outPeerHostName+" counter="+std::to_string(responseCounter)+"\n"); } } } } else if(startsWith(replyStr,"defer:clipboard")){ std::string msg; reply=sendClipboardControlFrames(outSessionSockFd,outSessionKeyId,outSessionKey,localHostName,tokens,&msg); if(startsWith(reply,"ok")) out<<"control "<<msg<<"\n"; } writeAll(client,reply); } close(client); };

    auto runOutboundHandshake = [&](const std::string &targetIp) -> int {
        out << "trying outbound connection to " << targetIp << ":" << kTunnelPort << "\n";

        int outSock = connectTcp(targetIp, kTunnelPort, 3000, err);
        if (outSock < 0) {
            out << "outbound connect failed\n";
            return 0;
        }

        setNonblock(outSock);
        int outFrames = 0;

        auto clientHello = makePeerClientHelloMaterial(localHostName, &error);
        if (clientHello.clientHelloBody.empty()) {
            err << "outbound ClientHello build failed: " << error << "\n";
            close(outSock);
            return outFrames;
        }

        Bytes outClientObject;
        if (!extractClientHandshakeMaterial(clientHello.clientHelloBody, nullptr, nullptr, &outClientObject, &error) ||
            outClientObject.empty()) {
            err << "outbound ClientHello material extract failed: " << error << "\n";
            close(outSock);
            return outFrames;
        }

        Bytes clientHelloPlain = wrapPacketBody(clientHello.clientHelloBody, 71, &error);
        if (clientHelloPlain.empty()) {
            err << "outbound ClientHello wrap failed\n";
            close(outSock);
            return outFrames;
        }

        Bytes clientHelloFrame = buildMarconiFrame(
            bootstrapKeyId,
            bootstrapKey,
            clientHelloPlain,
            randomBytes(12, &error),
            &error);
        if (writeAll(outSock, clientHelloFrame) <= 0) {
            err << "outbound ClientHello write failed\n";
            close(outSock);
            return outFrames;
        }

        out << "sent ClientHello outbound\n";

        Bytes outBuffer;
        bool outConnected = true;
        Bytes outServerPublicKey;
        PeerClientKeyExchangeMaterial outKeyExchange;
        Bytes outKeyExchangeSessionKeyId;
        Bytes outKeyExchangeSessionKey;
        bool sentPostKeyExchangePackets = false;
        auto outStart = Clock::now();
        outPeerHostName = peerState.valid ? peerState.peerHostName : std::string();
        std::uint32_t outPeerChannel = peerState.valid ? peerState.peerChannel : 0;
        std::uint32_t outLastSettingsCounter = 0;
        bool outSentSettings = false;
        bool outSentGlobalOwner = false;
        bool outSentInitialUnknownKeyboardSettings = false;
        std::uint32_t outLastSettingsResponseCounter = 0;
        Bytes outKbdLinkTail;

        auto sendPostKeyExchangePackets = [&]() {
            if (sentPostKeyExchangePackets || outKeyExchangeSessionKeyId.empty() || outKeyExchangeSessionKey.empty())
                return;

            Bytes globalPlain = makeGlobalSetOwnerPlaintext(localHostName, &error);
            if (!globalPlain.empty()) {
                writeAll(outSock, buildMarconiFrame(outKeyExchangeSessionKeyId, outKeyExchangeSessionKey, globalPlain, randomBytes(12, &error), &error));
                out << "sent outbound GlobalData(SetOwnerPacket) x1\n";
            } else {
                err << "outbound GlobalData build failed: " << error << "\n";
            }

            Bytes clientConnectPlain = makeDeviceDataPlaintextForInnerBody(
                makeClientDeviceConnectBody(localHostName, std::uint32_t(localChannel)),
                std::uint32_t(localChannel), kServerConnectInnerPad, kServerConnectOuterPad, bootstrapKeyId, bootstrapKey, &error);
            if (!clientConnectPlain.empty()) {
                writeAll(outSock, buildMarconiFrame(outKeyExchangeSessionKeyId, outKeyExchangeSessionKey, clientConnectPlain, randomBytes(12, &error), &error));
                out << "sent outbound DeviceData(ClientDeviceConnect) x1\n";
            } else {
                err << "outbound ClientDeviceConnect build failed: " << error << "\n";
            }

            Bytes heartbeatPlain = wrapPacketBody(buildHeartbeatBody(0), kHeartbeatPad, &error);
            if (!heartbeatPlain.empty()) {
                writeAll(outSock, buildMarconiFrame(outKeyExchangeSessionKeyId, outKeyExchangeSessionKey, heartbeatPlain, randomBytes(12, &error), &error));
                out << "sent outbound HeartbeatPacket\n";
            }

            sentPostKeyExchangePackets = true;
        };

        auto handleOutboundServerKeyExchange = [&](const Bytes &obody) {
            if (outKeyExchange.clientObject.empty() || outKeyExchange.privateKey.empty()) {
                err << "outbound ServerKeyExchange arrived before ClientKeyExchange material was ready\n";
                return false;
            }

            Bytes srvPub;
            Bytes serverSessionKeyId;
            Bytes serverObject;
            extractClientHandshakeMaterial(obody, &srvPub, &serverSessionKeyId, &serverObject, &error);
            if (srvPub.empty() || serverObject.empty()) {
                err << "outbound: failed to extract ServerKeyExchange: " << error << "\n";
                return false;
            }

            Bytes secret = deriveX25519SharedSecret(outKeyExchange.privateKey, srvPub, &error);
            if (secret.size() != 32) {
                err << "outbound: failed to derive ServerKeyExchange shared secret\n";
                return false;
            }

            Bytes salt(1, '\x01');
            salt += outKeyExchange.clientObject;
            salt += serverObject;
            outKeyExchangeSessionKey = deriveFromSecretAndSalt(secret, salt, 32, 1, "SHA512", &error);
            if (outKeyExchangeSessionKey.size() != 32) {
                err << "outbound: failed to derive ServerKeyExchange session key: " << error << "\n";
                return false;
            }

            outKeyExchangeSessionKeyId = !serverSessionKeyId.empty() ? serverSessionKeyId : outKeyExchange.sessionKeyId;
            out << "outbound keyExchangeSessionKey=" << bytesToHex(outKeyExchangeSessionKey)
                << " sessionKeyId=" << bytesToHex(left(outKeyExchangeSessionKeyId, 8)) << "\n";

            // After ServerKeyExchange, let sendPostKeyExchangePackets() handle all session packets
            // (previously had inline duplicate sends here that doubled the packet burst and crashed Windows)
            sendPostKeyExchangePackets();
            return true;
        };

        auto outHeartbeatTime = Clock::now();
        auto outHeartbeatCounter = std::uint32_t(0);
        while (outConnected && (runForever || elapsedMs(outStart) < 15000)) {
            processPreSessionControl();
            if (!fdReadable(outSock, 1000)) {
                // Windows closes the session when we initiate the first outbound heartbeat.
                // Stay passive here and only echo peer HeartbeatPacket frames when received.
                (void)outHeartbeatTime;
                (void)outHeartbeatCounter;
                processPreSessionControl();
                continue;
            }

            char obuf[8192];
            ssize_t on = recv(outSock, obuf, sizeof(obuf), 0);
            if (on < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                processPreSessionControl();
                continue;
            }
            if (on <= 0) {
                outConnected = false;
                break;
            }

            out << "outbound recv " << on << " bytes\n";
            outBuffer.append(obuf, std::size_t(on));
            Bytes orawFrame;
            while (takeOneFrame(&outBuffer, &orawFrame)) {
                Frame oframe;
                if (!parseMarconiFrame(orawFrame, &oframe, &error))
                    continue;

                out << "outbound frame keyId=" << bytesToHex(left(oframe.keyId, 8)) << " size=" << orawFrame.size() << "\n";
                if (oframe.keyId == bootstrapKeyId) {
                    Bytes opt;
                    if (!decryptAesGcm(oframe, bootstrapKey, &opt, &error)) {
                        err << "outbound: bootstrap decrypt failed: " << error << "\n";
                        continue;
                    }

                    int ooff = plaintextPacketOffset(opt);
                    Bytes obody = ooff >= 0 ? opt.substr(ooff) : opt;
                    std::string oklass;
                    Bytes opayload;
                    parseFarsPacket(obody, &oklass, &opayload);
                    out << "outbound boot " << oklass << " bytes=" << opt.size() << "\n";

                    if (oklass == "ServerHelloPacket" && outSessionKeyId.empty()) {
                        Bytes srvPub;
                        Bytes outServerObject;
                        extractClientHandshakeMaterial(obody, &srvPub, &outSessionKeyId, &outServerObject, &error);
                        if (srvPub.empty() || outServerObject.empty()) {
                            err << "outbound: failed to extract ServerHello: " << error << "\n";
                            outConnected = false;
                            break;
                        }

                        Bytes secret = deriveX25519SharedSecret(clientHello.privateKey, srvPub, &error);
                        if (secret.size() != 32) {
                            err << "outbound: failed to derive session key\n";
                            outConnected = false;
                            break;
                        }

                        Bytes salt(1, '\x01');
                        salt += outClientObject;
                        salt += outServerObject;
                        outSessionKey = deriveFromSecretAndSalt(secret, salt, 32, 1, "SHA512", &error);
                        if (outSessionKey.size() != 32) {
                            err << "outbound: failed to derive wrapped session key: " << error << "\n";
                            outConnected = false;
                            break;
                        }
                        outServerPublicKey = srvPub;
                        outSessionSockFd = outSock;
                        outSessionActive = true;
                        outSessionFrames = outFrames;
                        out << "outbound sessionKey=" << bytesToHex(outSessionKey)
                            << " sessionKeyId=" << bytesToHex(left(outSessionKeyId, 8)) << "\n";

                        // Real Windows flow: ClientHello -> ServerHello -> PromoteConnection (bootstrap),
                        // then first-session-key DeviceData. No ClientKeyExchange before first data.
                        {
                            Bytes promoteBody = makePromoteConnectionBody(localHostName, &error);
                            if (promoteBody.empty()) {
                                err << "outbound PromoteConnection build failed: " << error << "\n";
                            } else {
                                Bytes promotePlain = wrapPacketBody(promoteBody, 30, &error);
                                if (!promotePlain.empty()) {
                                    writeAll(outSock, buildMarconiFrame(bootstrapKeyId, bootstrapKey, promotePlain, randomBytes(12, &error), &error));
                                    out << "sent PromoteConnection outbound plain=" << promotePlain.size() << "\n";
                                }
                            }
                        }
                        // DeviceData(ClientDeviceConnect) first, matching captured .172 -> .27 pairing.
                        {
                            Bytes clientConnectInnerBody = makeClientDeviceConnectBody(localHostName, std::uint32_t(localChannel));
                            Bytes clientConnectPlain = makeDeviceDataPlaintextForInnerBody(
                                clientConnectInnerBody,
                                std::uint32_t(localChannel), kServerConnectInnerPad, kServerConnectOuterPad, bootstrapKeyId, bootstrapKey, &error);
                            out << "outbound ClientDeviceConnect inner=" << clientConnectInnerBody.size() << " plain=" << clientConnectPlain.size() << " bytes\n";
                            if (!clientConnectPlain.empty()) {
                                writeAll(outSock, buildMarconiFrame(outSessionKeyId, outSessionKey, clientConnectPlain, randomBytes(12, &error), &error));
                                out << "sent outbound DeviceData(ClientDeviceConnect)\n";
                            }
                        }
                        // Keep startup minimal. Captured Windows pairing sends only the
                        // first DeviceData(ClientDeviceConnect) session frame here; the
                        // initial SettingsPacket follows after peer ServerDeviceConnect.
                    } else if (oklass == "ServerKeyExchangePacket") {
                        handleOutboundServerKeyExchange(obody);
                    }
                    continue;
                }

                if (!outSessionKeyId.empty() && oframe.keyId == outSessionKeyId) {
                    Bytes opt;
                    if (!decryptAesGcm(oframe, outSessionKey, &opt, &error))
                        continue;

                    ++outFrames;
                    int ooff = plaintextPacketOffset(opt);
                    Bytes obody = ooff >= 0 ? opt.substr(ooff) : opt;
                    std::string oklass;
                    Bytes opayload;
                    parseFarsPacket(obody, &oklass, &opayload);
                    out << "outbound session " << oklass << " bytes=" << opt.size() << "\n";
                    if (oklass == "DeviceDataPacket") {
                        std::string innerClass;
                        Bytes innerPayload;
                        if (decryptInnerDeviceData(opayload, bootstrapKeyId, bootstrapKey, &innerClass, &innerPayload, &error)) {
                            out << "outbound DeviceData inner=" << innerClass << " payload=" << bytesToHex(innerPayload) << "\n";
                            if (innerClass == "ServerDeviceConnectPacket" || innerClass == "ClientDeviceConnectPacket") {
                                if (auto info = parseDeviceConnectPayload(innerPayload)) {
                                    outPeerHostName = info->hostName;
                                    outPeerChannel = info->channel;
                                    outPeerChannelKnown = true;
                                    outPeerChannelSt = outPeerChannel;
                                    outSessionFrames = outFrames;
                                    out << "outbound peer DeviceConnect host=" << outPeerHostName << " channel=" << outPeerChannel << "\n";
                                    PersistedPeerState updated;
                                    updated.valid = !targetIp.empty() && localChannel >= 0;
                                    updated.peerAddress = targetIp;
                                    updated.peerHostName = outPeerHostName;
                                    updated.localHostName = localHostName;
                                    updated.localChannel = std::uint32_t(localChannel);
                                    updated.peerChannel = outPeerChannel;
                                    updated.settingsCounter = peerState.settingsCounter;
                                    updated.enabled = peerState.enabled;
                                    if (savePeerState(stateFile, updated)) {
                                        peerState = updated;
                                        reconnectEnabled = true;
                                        out << "saved outbound paired peer " << outPeerHostName << "@" << targetIp << " state=" << stateFile << "\n";
                                    }
                                    if (innerClass == "ServerDeviceConnectPacket" && !outSentSettings) {
                                        const std::uint32_t responseCounter =
                                            peerState.settingsCounter > 0 ? peerState.settingsCounter : 1u;
                                        std::string errStr;
                                        Bytes plain = makeSettingsDeviceDataPlaintext(
                                            localHostName,
                                            std::uint32_t(localChannel),
                                            outPeerHostName,
                                            outPeerChannel,
                                            0xffffffffu,
                                            responseCounter,
                                            peerState.enabled,
                                            true,
                                            bootstrapKeyId,
                                            bootstrapKey,
                                            localSettingsKeyboardTail(),
                                            &errStr);
                                        const std::uint32_t localKeyboardChannel = std::uint32_t(localChannel);
                                        out << "building initial outbound Settings row host=" << localHostName
                                            << " channel=" << std::uint32_t(localChannel)
                                            << " keyboardChannel=" << localKeyboardChannel
                                            << " enabled=1; peerHost=" << outPeerHostName
                                            << " peerChannel=" << outPeerChannel
                                            << " peerKeyboardChannel=ffffffff"
                                            << " peerEnabled=" << (peerState.enabled ? 1 : 0) << "\n";
                                        if (!plain.empty()) {
                                            writeAll(outSock, buildMarconiFrame(outSessionKeyId, outSessionKey, plain, randomBytes(12, &errStr), &errStr));
                                            outSentSettings = true;
                                            outSentInitialUnknownKeyboardSettings = true;
                                            outLastSettingsCounter = responseCounter;
                                            outLastSettingsCounterSt = responseCounter;
                                            outLastSettingsResponseCounter = responseCounter;
                                            if (peerState.valid) {
                                                peerState.settingsCounter = responseCounter;
                                                savePeerState(stateFile, peerState);
                                            }
                                            out << "sent initial outbound DeviceData(SettingsPacket) x1 counter="
                                                << responseCounter << " peerKeyboardChannel=ffffffff\n";
                                        } else {
                                            err << "initial outbound SettingsPacket build failed: " << errStr << "\n";
                                        }
                                    }
                                }
                            } else if (innerClass == "SettingsPacket") {
                                size_t bsPos = opayload.find(bootstrapKeyId);
                                if (bsPos != Bytes::npos && bsPos + 36 <= opayload.size()) {
                                    uint32_t bsFrameLen =
                                        (static_cast<uint32_t>(static_cast<unsigned char>(opayload[bsPos + 32])) << 24) |
                                        (static_cast<uint32_t>(static_cast<unsigned char>(opayload[bsPos + 33])) << 16) |
                                        (static_cast<uint32_t>(static_cast<unsigned char>(opayload[bsPos + 34])) << 8) |
                                        static_cast<uint32_t>(static_cast<unsigned char>(opayload[bsPos + 35]));
                                    size_t bsTotal = bsPos + 36 + bsFrameLen;
                                    if (bsTotal + 84 <= opayload.size()) {
                                        outKbdLinkTail = Bytes(opayload.begin() + bsTotal, opayload.begin() + bsTotal + 84);
                                        out << "captured outbound SettingsPacket keyboard-link tail bytes=" << outKbdLinkTail.size() << "\n";
                                    }
                                }
                                outLastSettingsCounter = settingsCounterFromPayload(innerPayload, outLastSettingsCounter);
                                outLastSettingsCounterSt = outLastSettingsCounter;
                                peerState.settingsCounter = outLastSettingsCounter;
                                if (peerState.valid)
                                    savePeerState(stateFile, peerState);
                                out << "received outbound SettingsPacket counter=" << outLastSettingsCounter << "\n";
                                const auto settingsRows = parseSettingsRows(innerPayload);
                                const bool settingsHasEmptyFullRow = settingsPayloadHasEmptyFullRow(innerPayload);
                                const std::uint32_t expectedLocalSettingsChannel = std::uint32_t(localChannel);
                                const std::uint32_t expectedPeerSettingsChannel = outPeerChannel;
                                bool sawLocalSettingsRow = false;
                                bool sawPeerSettingsRow = false;
                                bool localSettingsRowResolved = false;
                                bool peerSettingsRowResolved = false;
                                for (const auto &row : settingsRows) {
                                    out << "outbound peer Settings row host=" << row.hostName
                                        << " channel=" << row.channel
                                        << " keyboardChannel=" << row.keyboardChannel
                                        << " enabled=" << int(row.enabled) << "\n";
                                    if (row.hostName == localHostName) {
                                        sawLocalSettingsRow = true;
                                        localSettingsRowResolved = localSettingsRowResolved
                                            || (row.channel == expectedLocalSettingsChannel
                                                && row.keyboardChannel == expectedLocalSettingsChannel);
                                    }
                                    if (row.hostName == outPeerHostName) {
                                        sawPeerSettingsRow = true;
                                        peerSettingsRowResolved = peerSettingsRowResolved
                                            || (row.channel == expectedPeerSettingsChannel
                                                && row.keyboardChannel == expectedPeerSettingsChannel);
                                    }
                                }
                                const bool settingsRowsFullyResolved = localSettingsRowResolved && peerSettingsRowResolved;
                                if (!settingsRows.empty() && !settingsRowsFullyResolved) {
                                    out << "outbound Settings rows not fully resolved localRow=" << (sawLocalSettingsRow ? 1 : 0)
                                        << "/" << (localSettingsRowResolved ? 1 : 0)
                                        << " peerRow=" << (sawPeerSettingsRow ? 1 : 0)
                                        << "/" << (peerSettingsRowResolved ? 1 : 0) << "\n";
                                }
                                if (settingsHasEmptyFullRow)
                                    out << "outbound Settings contains empty placeholder row; waiting for normalized follow-up\n";
                                std::uint32_t responseCounter = 0;
                                if (!outSentSettings) {
                                    responseCounter = outLastSettingsCounter + 1;
                                } else if (outLastSettingsCounter > outLastSettingsResponseCounter) {
                                    if (settingsRowsFullyResolved) {
                                        out << "higher-counter Settings resolved both rows; mirroring normalized state\n";
                                        responseCounter = outLastSettingsCounter;
                                    } else {
                                        out << "higher-counter Settings did not fully resolve local/peer rows; waiting for corrected peer Settings\n";
                                    }
                                } else if (outLastSettingsCounter == outLastSettingsResponseCounter
                                        && settingsRowsFullyResolved
                                        && !settingsHasEmptyFullRow) {
                                    out << "same-counter Settings resolved both rows; mirroring final state\n";
                                    responseCounter = outLastSettingsCounter;
                                }
                                if (responseCounter != 0) {
                                    std::string errStr;
                                    Bytes plain;
                                    plain = makeSettingsDeviceDataPlaintext(
                                        localHostName,
                                        std::uint32_t(localChannel),
                                        outPeerHostName,
                                        outPeerChannel,
                                        responseCounter,
                                        peerState.enabled,
                                        true,
                                        bootstrapKeyId,
                                        bootstrapKey,
                                        localSettingsKeyboardTail(),
                                        &errStr);
                                    const std::uint32_t localKeyboardChannel = std::uint32_t(localChannel);
                                    out << "building outbound Settings row host=" << localHostName
                                        << " channel=" << std::uint32_t(localChannel)
                                        << " keyboardChannel=" << localKeyboardChannel
                                        << " enabled=1; peerHost=" << outPeerHostName
                                        << " peerChannel=" << outPeerChannel
                                        << " peerKeyboardChannel=" << outPeerChannel
                                        << " peerEnabled=" << (peerState.enabled ? 1 : 0) << "\n";
                                    if (!plain.empty())
                                        writeAll(outSock, buildMarconiFrame(outSessionKeyId, outSessionKey, plain, randomBytes(12, &errStr), &errStr));
                                    outSentSettings = true;
                                    outLastSettingsCounter = responseCounter;
                                    outLastSettingsCounterSt = responseCounter;
                                    outLastSettingsResponseCounter = responseCounter;
                                    if (peerState.valid) {
                                        peerState.settingsCounter = responseCounter;
                                        savePeerState(stateFile, peerState);
                                    }
                                    outSentInitialUnknownKeyboardSettings = false;
                                    out << "sent outbound DeviceData(SettingsPacket) x1 counter=" << responseCounter << "\n";
                                } else if (outSentInitialUnknownKeyboardSettings) {
                                    out << "received same-counter Settings after initial ffffffff peer keyboard row; waiting for corrected peer Settings\n";
                                }
                                // Do not initiate a Flow switch as part of pairing. Captured Windows pairing
                            } else if (innerClass == "InitiateFlowPacket") {
                                notePeerInitiateFlow(innerPayload, "outbound peer");
                                for (int i = 0; i < 1; ++i) {
                                    Bytes plain = makeSetCurrentHostDeviceDataPlaintext(std::uint32_t(localChannel), bootstrapKeyId, bootstrapKey, &error);
                                    if (!plain.empty())
                                        writeAll(outSock, buildMarconiFrame(outSessionKeyId, outSessionKey, plain, randomBytes(12, &error), &error));
                                }
                                out << "sent outbound DeviceData(SetCurrentHost) x1\n";
                            } else if (innerClass == "SetCurrentHostPacket") {
                                // Windows echoes SetCurrentHost during return-to-local handoff.
                                switchLocalHidFromSetCurrentHost(innerPayload, "outbound peer", false);
                            }
                        } else {
                            err << "failed to decrypt outbound DeviceData inner: " << error << "\n";
                        }
                    } else if (oklass == "GlobalDataPacket") {
                        std::string globalInnerClass;
                        Bytes globalInnerPayload;
                        std::string globalOwnerHost;
                        if (parseGlobalDataPayload(opayload, &globalInnerClass, &globalInnerPayload, &globalOwnerHost)) {
                            out << "outbound GlobalData owner=" << globalOwnerHost << " inner=" << globalInnerClass << " payload=" << bytesToHex(globalInnerPayload) << "\n";
                            if (globalInnerClass == "SetOwnerPacket") {
                                // Official Windows transitions end on the peer's GlobalData(SetOwnerPacket)
                                // confirmation. Sending our own owner packet back here triggers disconnects.
                                outSentGlobalOwner = true;
                                out << "received outbound GlobalData(SetOwnerPacket) confirmation; no reply\n";
                            }
                        } else {
                            out << "outbound GlobalData parse failed: " << bytesToHex(opayload) << "\n";
                        }
                    } else if (oklass == "HeartbeatPacket") {
                        Bytes heartbeatPlaintext = wrapPacketBody(obody, kHeartbeatPad, &error);
                        if (!heartbeatPlaintext.empty()) {
                            writeAll(outSock, buildMarconiFrame(outSessionKeyId, outSessionKey, heartbeatPlaintext, randomBytes(12, &error), &error));
                            out << "echoed outbound HeartbeatPacket\n";
                            outHeartbeatTime = Clock::now();
                            outSessionActive = true;
                            outSessionFrames = outFrames;
                            if (!outPeerHostName.empty()) outPeerHostName = outPeerHostName;
                            outPeerChannelKnown = true;
                            outPeerChannelSt = outPeerChannel;
                            outSessionKeyId = outSessionKeyId;
                            outSessionKey = outSessionKey;
                            outSessionSockFd = outSock;
                        }
                    } else if (oklass == "ServerKeyExchangePacket")
                        handleOutboundServerKeyExchange(obody);
                }

                if (!outKeyExchangeSessionKeyId.empty() && oframe.keyId == outKeyExchangeSessionKeyId) {
                    Bytes opt;
                    if (!decryptAesGcm(oframe, outKeyExchangeSessionKey, &opt, &error))
                        continue;

                    ++outFrames;
                    int ooff = plaintextPacketOffset(opt);
                    Bytes obody = ooff >= 0 ? opt.substr(ooff) : opt;
                    std::string oklass;
                    Bytes opayload;
                    parseFarsPacket(obody, &oklass, &opayload);
                    out << "outbound keyExchange session " << oklass << " bytes=" << opt.size() << "\n";
                }
            }
        }

        out << "outbound finished frames=" << outFrames << " connected=" << (outConnected ? 1 : 0) << "\n";
        outSessionActive = false;
        outSessionSockFd = -1;
        close(outSock);
        return outFrames;
    };

    while(true){ auto loopStart=Clock::now(); int sock=-1; std::string peerIp; std::uint16_t peerPort=0;
        while((runForever||elapsedMs(loopStart)<timeoutMs)&&sock<0){ if(advertisingActive()) sendPresence(); if((udpFd>=0&&fdReadable(udpFd,50))||(udpPeerFd>=0&&fdReadable(udpPeerFd,50))) drainDiscovery(); processPreSessionControl(); if(!pendingOutboundPeer.empty()){ std::string target=pendingOutboundPeer; pendingOutboundPeer.clear(); lastSavedPeerOutboundMs=elapsedMs(daemonStart); runOutboundHandshake(target); queuedSavedPeerOutbound=false; } if(fdReadable(serverFd,900)) sock=acceptPending(serverFd,&peerIp,&peerPort); }
        if(sock<0){ err<<"no TCP peer connected\n"; close(serverFd); if(controlFd>=0)close(controlFd); if(udpFd>=0)close(udpFd); if(udpPeerFd>=0)close(udpPeerFd); return 1; }
        out << "accepted " << peerIp << ":" << peerPort << "\n";
        Bytes buffer, sessionKeyId, sessionKey, serverHelloPlaintext, serverPublicKey; bool sentServerConnect=false,sentSettings=false,sentInitiateFlow=false,sentSetCurrent=false,sentGlobalOwner=false,outboundAttempted=false,connected=true; std::string peerHostName=(peerState.valid&&!peerState.peerHostName.empty())?peerState.peerHostName:std::string(); bool peerChannelKnown=false; std::uint32_t peerChannel=0,lastSettingsCounter=0; int sessionFrames=0;
        auto sendInitiateFlowCommand=[&](std::uint32_t direction,float position,int count,std::string *message){ if(sessionKeyId.empty()||sessionKey.empty()||!connected){ if(message)*message="no active Flow session"; return false;} count=std::clamp(count,1,10); bool reverseShape=direction==0; for(int i=0;i<count;++i){ Bytes plain=makeInitiateFlowDeviceDataPlaintext(std::uint32_t(localChannel),direction,position,reverseShape?kInitiateFlowReverseInnerPad:kInitiateFlowForwardInnerPad,reverseShape?kInitiateFlowReverseOuterPad:kInitiateFlowForwardOuterPad,bootstrapKeyId,bootstrapKey,&error); if(plain.empty()){ if(message)*message="failed to build InitiateFlowPacket: "+error; return false;} Bytes response=buildMarconiFrame(sessionKeyId,sessionKey,plain,randomBytes(12,&error),&error); if(response.empty()){ if(message)*message="failed to encrypt InitiateFlowPacket: "+error; return false;} writeAll(sock,response);} if(message)*message="sent InitiateFlowPacket direction="+std::to_string(direction)+" pos="+fmtFloat(position)+" count="+std::to_string(count); return true; };
        auto processControl=[&](){ if(!controlEnabled) return; while(true){ int client=acceptPending(controlFd); if(client<0) break; if(fdReadable(client,2000)){ char buf[4096]; ssize_t n=recv(client,buf,sizeof(buf),0); Args tokens=splitWhitespace(n>0?trim(std::string(buf,n)):""); Bytes reply=handleServerControl(tokens,connected,peerHostName,peerChannelKnown,peerChannel,sessionFrames,sessionKeyId,[&](){ std::string directionValue=tokenValue(tokens,"direction"), posValue=tokenValue(tokens,"pos"), countValue=tokenValue(tokens,"count"), hidIndexValue=tokenValue(tokens,"hid-index"), hidTimeoutValue=tokenValue(tokens,"hid-timeout-ms"); std::uint32_t direction=0; auto posParsed=posValue.empty()?std::optional<double>(0.55):parseDouble(posValue); auto countParsed=countValue.empty()?std::optional<int>(4):parseInt(countValue); auto hidIndexParsed=parseInt(hidIndexValue); auto hidTimeoutParsed=hidTimeoutValue.empty()?std::optional<int>(1000):parseInt(hidTimeoutValue); if(directionValue.empty()||!parseDirectionValue(directionValue,&direction)) return Bytes("error invalid direction; use 0|1|forward|reverse|left|right\n"); if(!posParsed||*posParsed<0.0||*posParsed>1.0) return Bytes("error invalid pos; use 0.0..1.0\n"); if(!countParsed||*countParsed<=0||*countParsed>10) return Bytes("error invalid count; use 1..10\n"); if(!hidIndexValue.empty()&&(!hidIndexParsed||*hidIndexParsed<0)) return Bytes("error invalid hid-index; run hid-list first\n"); if(!hidTimeoutParsed||*hidTimeoutParsed<=0) return Bytes("error invalid hid-timeout-ms\n"); std::string message; bool sent=sendInitiateFlowCommand(direction,float(*posParsed),*countParsed,&message); out<<"control "<<message<<"; waiting for peer SetCurrentHost\n"; if(!sent) return Bytes("error "+message+"\n"); return Bytes("ok "+message+"; waiting for peer SetCurrentHost\n"); });
            // Handle deferred commands requiring session context
            { std::string replyStr(reply.begin(),reply.end());
              if(startsWith(replyStr,"defer:unpair")){ connected=false; reply=Bytes("ok unpaired\n"); }
              else if(startsWith(replyStr,"defer:disable")){ if(!connected||!peerChannelKnown) reply=Bytes("error no active Flow session with known peer\n"); else { peerState.enabled=false; savePeerState(stateFile,peerState); std::uint32_t responseCounter=lastSettingsCounter+1; std::string errStr; Bytes plain=makeSettingsDeviceDataPlaintext(localHostName,std::uint32_t(localChannel),peerHostName,peerChannel,responseCounter,false,true,bootstrapKeyId,bootstrapKey,&errStr); writeAll(sock,buildMarconiFrame(sessionKeyId,sessionKey,plain,randomBytes(12,&errStr),&errStr)); out<<"control disable: sent SettingsPacket(peerEnabled=false) x1 counter="<<responseCounter<<"\n"; reply=Bytes("ok disabled peer="+peerHostName+"\n"); } }
              else if(startsWith(replyStr,"defer:enable")){ if(!connected||!peerChannelKnown) reply=Bytes("error no active Flow session with known peer\n"); else { peerState.enabled=true; savePeerState(stateFile,peerState); std::uint32_t responseCounter=lastSettingsCounter+1; std::string errStr; Bytes plain=makeSettingsDeviceDataPlaintext(localHostName,std::uint32_t(localChannel),peerHostName,peerChannel,responseCounter,true,true,bootstrapKeyId,bootstrapKey,&errStr); writeAll(sock,buildMarconiFrame(sessionKeyId,sessionKey,plain,randomBytes(12,&errStr),&errStr)); out<<"control enable: sent SettingsPacket(peerEnabled=true) x1 counter="<<responseCounter<<"\n"; reply=Bytes("ok enabled peer="+peerHostName+"\n"); } }
              else if(startsWith(replyStr,"defer:clipboard")){ std::string msg; reply=sendClipboardControlFrames(sock,sessionKeyId,sessionKey,localHostName,tokens,&msg); if(startsWith(reply,"ok")) out<<"control "<<msg<<"\n"; }
            }
            writeAll(client,reply); } close(client);} };
        std::uint8_t heartbeatCounter=0; auto lastHeartbeatTime=Clock::now();
        while((runForever||elapsedMs(loopStart)<timeoutMs)&&connected){ processControl(); if(!fdReadable(sock,1000)){ if(advertisingActive()) sendPresence(); if((udpFd>=0&&fdReadable(udpFd,10))||(udpPeerFd>=0&&fdReadable(udpPeerFd,10))) drainDiscovery(); if(!sessionKeyId.empty()&&elapsedMs(lastHeartbeatTime)>=5000){ Bytes hbPlain=wrapPacketBody(buildHeartbeatBody(heartbeatCounter++),kHeartbeatPad,&error); if(!hbPlain.empty()){ Bytes hbFrame=buildMarconiFrame(sessionKeyId,sessionKey,hbPlain,randomBytes(12,&error),&error); if(writeAll(sock,hbFrame)>0) out<<"sent HeartbeatPacket counter="<<int(heartbeatCounter-1)<<"\n"; } lastHeartbeatTime=Clock::now(); } processControl(); continue; } char buf[8192]; ssize_t n=recv(sock,buf,sizeof(buf),0); if(n<0&&(errno==EAGAIN||errno==EWOULDBLOCK)){processControl();continue;} if(n<=0){ connected=false; break; } out<<"TCP recv "<<n<<" bytes hex="<<bytesToHex(Bytes(buf,std::min(std::size_t(n),std::size_t(64))))<<"\n"; buffer.append(buf,std::size_t(n)); Bytes rawFrame; while(takeOneFrame(&buffer,&rawFrame)){ processControl(); Frame frame; if(!parseMarconiFrame(rawFrame,&frame,&error)){ err<<"failed to parse frame: "<<error<<"\n"; continue;} if(frame.keyId==bootstrapKeyId){ Bytes plaintext; if(!decryptAesGcm(frame,bootstrapKey,&plaintext,&error)){err<<"failed to decrypt bootstrap frame: "<<error<<"\n";continue;} int offset=plaintextPacketOffset(plaintext); Bytes body=offset>=0?plaintext.substr(offset):plaintext; std::string klass; Bytes payload; parseFarsPacket(body,&klass,&payload); out<<"boot "<<klass<<" bytes="<<plaintext.size()<<"\n"; if(klass=="ClientHelloPacket"){ out<<"clientBody hex="<<bytesToHex(body)<<"\n"; if(serverHelloPlaintext.empty()){ auto material=makePeerServerHelloMaterial(body,localHostName,&error); if(material.serverHelloBody.empty()){err<<"failed to build ServerHello: "<<error<<"\n"; close(sock); return 1;} sessionKeyId=material.sessionKeyId; sessionKey=material.sessionKey; serverPublicKey=material.publicKey; serverHelloPlaintext=wrapPacketBody(material.serverHelloBody,kServerHelloPad,&error); if(serverHelloPlaintext.empty()){err<<"failed to wrap ServerHello: "<<error<<"\n"; close(sock); return 1;} out<<"derived sessionKey="<<bytesToHex(sessionKey)<<" sessionKeyId="<<bytesToHex(left(sessionKeyId,8))<<" serverPublic="<<bytesToHex(serverPublicKey)<<"\n";} Bytes response=buildMarconiFrame(bootstrapKeyId,bootstrapKey,serverHelloPlaintext,randomBytes(12,&error),&error); writeAll(sock,response); out<<"sent ServerHello\n"; } else if(klass=="PromoteConnectionPacket"){ out<<"got PromoteConnection body="<<bytesToHex(body)<<"\n"; } continue; }
                if(!sessionKeyId.empty()&&frame.keyId==sessionKeyId){ Bytes plaintext; if(!decryptAesGcm(frame,sessionKey,&plaintext,&error)){err<<"failed to decrypt session frame: "<<error<<"\n";continue;} ++sessionFrames; int offset=plaintextPacketOffset(plaintext); Bytes body=offset>=0?plaintext.substr(offset):plaintext; std::string klass; Bytes payload; parseFarsPacket(body,&klass,&payload); if(klass=="DeviceDataPacket"){ std::string innerClass; Bytes innerPayload; if(decryptInnerDeviceData(payload,bootstrapKeyId,bootstrapKey,&innerClass,&innerPayload,&error)){ out<<"session DeviceData inner="<<innerClass<<" payload="<<bytesToHex(innerPayload)<<"\n"; if(innerClass=="ClientDeviceConnectPacket"){ if(auto info=parseDeviceConnectPayload(innerPayload)){ peerHostName=info->hostName; peerChannel=info->channel; peerChannelKnown=true; out<<"peer DeviceConnect host="<<peerHostName<<" channel="<<peerChannel<<"\n"; PersistedPeerState updated; updated.valid=!peerIp.empty()&&localChannel>=0; updated.peerAddress=peerIp; updated.peerHostName=peerHostName; updated.localHostName=localHostName; updated.localChannel=std::uint32_t(localChannel); updated.peerChannel=peerChannel; updated.settingsCounter=peerState.settingsCounter; updated.enabled=peerState.enabled; if(savePeerState(stateFile,updated)){ peerState=updated; reconnectEnabled=true; out<<"saved paired peer "<<peerHostName<<"@"<<peerIp<<" state="<<stateFile<<"\n"; }} if(!sentServerConnect){ Bytes plain=makeServerConnectDeviceDataPlaintext(localHostName,std::uint32_t(localChannel),bootstrapKeyId,bootstrapKey,&error); writeAll(sock,buildMarconiFrame(sessionKeyId,sessionKey,plain,randomBytes(12,&error),&error)); sentServerConnect=true; out<<"sent DeviceData(ServerDeviceConnect) x1\n"; }
                    // Do not start a second outbound connection while handling an inbound session.
                    // This double-handshake is crash-prone on Windows Logi Options+.
                } else if(innerClass=="SettingsPacket"){ lastSettingsCounter=settingsCounterFromPayload(innerPayload,lastSettingsCounter); peerState.settingsCounter=lastSettingsCounter; if(peerState.valid) savePeerState(stateFile,peerState); out<<"peer Settings counter="<<lastSettingsCounter<<"\n"; if(!sentSettings){ std::uint32_t responseCounter=lastSettingsCounter+1; Bytes plain=makeSettingsDeviceDataPlaintext(localHostName,std::uint32_t(localChannel),peerHostName,peerChannel,responseCounter,peerState.enabled,true,bootstrapKeyId,bootstrapKey,&error); writeAll(sock,buildMarconiFrame(sessionKeyId,sessionKey,plain,randomBytes(12,&error),&error)); sentSettings=true; out<<"sent DeviceData(SettingsPacket) x1 counter="<<responseCounter<<"\n";} sentInitiateFlow=true;} else if(innerClass=="InitiateFlowPacket"&&!sentSetCurrent){ notePeerInitiateFlow(innerPayload, "peer"); for(int i=0;i<1;++i){ Bytes plain=makeSetCurrentHostDeviceDataPlaintext(std::uint32_t(localChannel),bootstrapKeyId,bootstrapKey,&error); writeAll(sock,buildMarconiFrame(sessionKeyId,sessionKey,plain,randomBytes(12,&error),&error)); } sentSetCurrent=true; out<<"sent DeviceData(SetCurrentHost) x1\n"; } else if(innerClass=="SetCurrentHostPacket"){ out<<"peer SetCurrentHost acknowledged\n"; switchLocalHidFromSetCurrentHost(innerPayload, "peer", false); if(!sentGlobalOwner){ for(int i=0;i<1;++i){ Bytes plain=makeGlobalSetOwnerPlaintext(localHostName,&error); writeAll(sock,buildMarconiFrame(sessionKeyId,sessionKey,plain,randomBytes(12,&error),&error)); } sentGlobalOwner=true; out<<"sent GlobalData(SetOwnerPacket self) x1\n"; }} } else err<<"failed to decrypt DeviceData inner: "<<error<<"\n"; } else if(klass=="HeartbeatPacket"){ out<<"session HeartbeatPacket payload="<<bytesToHex(payload)<<"\n"; Bytes heartbeatPlaintext=wrapPacketBody(body,kHeartbeatPad,&error); writeAll(sock,buildMarconiFrame(sessionKeyId,sessionKey,heartbeatPlaintext,randomBytes(12,&error),&error)); out<<"echoed HeartbeatPacket\n"; } else out<<"session "<<klass<<" payload="<<bytesToHex(payload)<<"\n"; continue; }
                err<<"unknown keyId="<<bytesToHex(left(frame.keyId,8))<<"\n";
            }}
        out << "serve-peer finished sessionFrames=" << sessionFrames
            << " socketState=" << (connected ? 1 : 0)
            << " error=" << strerror(errno) << "\n";
        int result = sessionFrames > 0 ? 0 : 3;
        close(sock);
        pingedBeaconSources.clear();
        out << "cleared pingedBeaconSources for reconnect\n";
        if (!runForever) {
            close(serverFd);
            if (controlFd >= 0) close(controlFd);
            if (udpFd >= 0) close(udpFd);
            if (udpPeerFd >= 0) close(udpPeerFd);
            return result;
        }
        runOutboundHandshake(peerIp);
            out<<"waiting for reconnect\n"; sleepMs(500);
    }
}

bool queryControlStatus(const std::string &host, int port, Bytes *reply)
{
    std::ostringstream ignored;
    int fd = connectTcp(host, static_cast<std::uint16_t>(port), 500, ignored);
    if (fd < 0) return false;
    writeAll(fd, "status\n");
    char buf[4096] = {};
    if (!fdReadable(fd, 500)) { close(fd); return false; }
    const ssize_t n = recv(fd, buf, sizeof(buf), 0);
    close(fd);
    if (n <= 0) return false;
    if (reply) reply->assign(buf, static_cast<std::size_t>(n));
    return true;
}

int waitForAdvertiseCompletion(const std::string &host, int port, int timeoutMs, std::ostream &out)
{
    const auto start = Clock::now();
    while (elapsedMs(start) < timeoutMs) {
        Bytes status;
        if (queryControlStatus(host, port, &status) && status.find("connected=1") != Bytes::npos) {
            out << "advertise completed: peer connected\n";
            return 0;
        }
        const int remaining = timeoutMs - static_cast<int>(elapsedMs(start));
        sleepMs(std::min(250, std::max(1, remaining)));
    }
    return 0;
}

int commandControl(const Args &args, std::ostream &out, std::ostream &err)
{
    std::string host=argValue(args,"--host"); if(host.empty()) host="127.0.0.1"; const std::string portValue=argValue(args,"--port"); int port=59900; if(!portValue.empty()){ auto v=parseInt(portValue); if(!v){err<<"invalid --host/--port\n";return 2;} port=*v; }
    if(!validIpOrAny(host)||port<=0||port>65535){err<<"invalid --host/--port\n";return 2;}
    std::string mode; for(const auto &arg:args) if(!startsWith(arg,"--")&&arg!=host&&arg!=portValue){mode=arg;break;} if(mode.empty()) mode="status";
    std::string request; int advertiseBlockMs=0; int responseTimeoutMs=3000;
    if(mode=="status") request="status\n";
    else if(mode=="advertise"){ if(hasArg(args,"stop")) request="advertise stop\n"; else { std::string secondsValue=argValue(args,"--seconds"); if(secondsValue.empty()) secondsValue=argValue(args,"--duration"); std::string msValue=argValue(args,"--ms"); bool ok=true; if(!msValue.empty()){auto v=parseInt(msValue);ok=bool(v);if(v)advertiseBlockMs=*v;request="advertise ms="+msValue+"\n";} else if(!secondsValue.empty()){auto v=parseDouble(secondsValue);ok=bool(v);if(v)advertiseBlockMs=int(*v*1000.0);request="advertise seconds="+secondsValue+"\n";} else {advertiseBlockMs=30000;request="advertise seconds=30\n";} if(!ok||advertiseBlockMs<=0||advertiseBlockMs>600000){err<<"invalid advertise duration; use --seconds/--ms up to 600s\n";return 2;} if(hasArg(args,"--no-block")) advertiseBlockMs=0; }}
    else if(mode=="scan"){ std::string secondsValue=argValue(args,"--seconds"); if(secondsValue.empty()) secondsValue=argValue(args,"--duration"); std::string timeoutValue=argValue(args,"--timeout-ms"); int scanMs=3000; bool ok=true; request="scan"; if(!timeoutValue.empty()){ auto v=parseInt(timeoutValue); ok=bool(v); if(v) scanMs=*v; request += " timeout-ms="+timeoutValue; } else if(!secondsValue.empty()){ auto v=parseDouble(secondsValue); ok=bool(v); if(v) scanMs=int(*v*1000.0); request += " seconds="+secondsValue; } if(!ok||scanMs<=0||scanMs>30000){err<<"invalid scan duration; use --seconds/--timeout-ms up to 30s\n";return 2;} responseTimeoutMs=scanMs+1500; if(hasArg(args,"--passive")) request += " passive"; if(hasArg(args,"--debug")) request += " debug"; request += "\n"; }
    else if(mode=="switch"){ std::string directionValue=argValue(args,"--direction"), posValue=argValue(args,"--pos"), countValue=argValue(args,"--count"), hidIndexValue=argValue(args,"--hid-index"), hidTimeoutValue=argValue(args,"--hid-timeout-ms"); std::uint32_t direction=0; auto pos=posValue.empty()?std::optional<double>(0.55):parseDouble(posValue); auto count=countValue.empty()?std::optional<int>(4):parseInt(countValue); auto hidIndex=parseInt(hidIndexValue); auto hidTimeout=parseInt(hidTimeoutValue); if(directionValue.empty()||!parseDirectionValue(directionValue,&direction)){err<<"switch requires --direction 0|1|forward|reverse|left|right\n";return 2;} if(!pos||*pos<0.0||*pos>1.0){err<<"invalid --pos; use 0.0..1.0\n";return 2;} if(!count||*count<=0||*count>10){err<<"invalid --count; use 1..10\n";return 2;} if(!hidIndexValue.empty()&&(!hidIndex||*hidIndex<0)){err<<"invalid --hid-index; run hid-list first\n";return 2;} if(!hidTimeoutValue.empty()&&(!hidTimeout||*hidTimeout<=0)){err<<"invalid --hid-timeout-ms\n";return 2;} request="switch direction="+std::to_string(direction)+" pos="+fmtFloat(*pos,6)+" count="+std::to_string(*count); if(hasArg(args,"--no-hid")||hasArg(args,"--flow-only")) request += " no-hid"; if(!hidIndexValue.empty()) request += " hid-index="+std::to_string(*hidIndex); if(!hidTimeoutValue.empty()) request += " hid-timeout-ms="+std::to_string(*hidTimeout); if(hasArg(args,"--hid-dry-run")) request += " hid-dry-run"; request += "\n"; }
    else if(mode=="unpair"){ request="unpair\n"; }
    else if(mode=="clipboard"||mode=="clip"){ std::string hex=argValue(args,"--hex"); if(hex.empty()) hex=argValue(args,"--data"); std::string format=argValue(args,"--format"); std::string seq=argValue(args,"--seq"); if(hex.empty()){err<<"clipboard requires --hex <utf8-hex>\n";return 2;} if(!isHexString(hex)){err<<"invalid --hex; use even-length hex\n";return 2;} request="clipboard hex="+hex; if(!format.empty()) request += " format="+format; if(!seq.empty()) request += " seq="+seq; request += "\n"; }
    else if(mode=="disable"){ request="disable\n"; }
    else if(mode=="enable"){ request="enable\n"; }
    else {err<<"unknown control command: "<<mode<<"\n";return 2;}
    int fd=connectTcp(host,std::uint16_t(port),2000,err); if(fd<0){err<<"failed to connect to control "<<host<<":"<<port<<": "<<strerror(errno)<<"\n";return 1;} writeAll(fd,request); Bytes reply; char buf[4096]; if(!fdReadable(fd,responseTimeoutMs)){err<<"control command timed out\n";close(fd);return 1;} ssize_t n=recv(fd,buf,sizeof(buf),0); if(n>0) reply.assign(buf,std::size_t(n)); out<<reply; out.flush(); close(fd); if(!startsWith(reply,"ok")) return 1; if(advertiseBlockMs>0) return waitForAdvertiseCompletion(host,port,advertiseBlockMs,out); return 0;
}

} // namespace

int main(int argc, char **argv)
{
    Args args;
    for (int i = 0; i < argc; ++i) args.emplace_back(argv[i]);
    if (args.size() < 2 || args[1] == "--help" || args[1] == "-h") { usage(std::cout); return args.size() < 2 ? 2 : 0; }
    const std::string command = args[1];
    Args rest(args.begin() + 2, args.end());
    if (command == "scan") return commandScan(rest, std::cout, std::cerr);
    if (command == "pair") return commandPair(rest, std::cout, std::cerr);
    if (command == "serve-peer") return commandServePeer(rest, std::cout, std::cerr);
    if (command == "daemon") {
        Args daemonArgs = rest;
        if (rejectRemovedLocalChannel(daemonArgs, std::cerr)) return 2;
        if (flowChannelValue(daemonArgs).empty()) daemonArgs.push_back("--auto-flow-channel");
        if (!hasArg(daemonArgs, "--forever")) daemonArgs.push_back("--forever");
        if (argValue(daemonArgs, "--control-port").empty()) { daemonArgs.push_back("--control-port"); daemonArgs.push_back("59900"); }
        if (!hasArg(daemonArgs, "--auto-advertise") && !hasArg(daemonArgs, "--manual-advertise")) daemonArgs.push_back("--manual-advertise");
        removeAll(&daemonArgs, "--auto-advertise");
        return commandServePeer(daemonArgs, std::cout, std::cerr);
    }
    if (command == "control") return commandControl(rest, std::cout, std::cerr);
    if (command == "hid-list") return commandHidList(rest, std::cout, std::cerr);
    if (command == "hid-switch") return commandHidSwitch(rest, std::cout, std::cerr);
    std::cerr << "unknown command: " << command << "\n";
    usage(std::cerr);
    return 2;
}
