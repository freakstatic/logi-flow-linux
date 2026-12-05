#include "logi/flow/cli/CliControlProtocol.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/CliUsage.hpp"

#include <algorithm>
#include <charconv>
#include <sstream>
#include <utility>

namespace logi::flow::cli {

namespace {

bool controlFlag(const ControlFields& fields, const std::string& key) {
    const auto it = fields.find(key);
    return it != fields.end() && (it->second == "1" || it->second == "true");
}

std::string controlField(const ControlFields& fields, const std::string& key, const std::string& fallback = "unknown") {
    const auto it = fields.find(key);
    return it == fields.end() || it->second.empty() ? fallback : it->second;
}

std::string easySwitchChannelLabel(const std::string& rawChannel) {
    const auto parsed = parseInt(rawChannel);
    if (!parsed || *parsed < 0)
        return rawChannel.empty() ? "unknown" : rawChannel;
    return std::to_string(*parsed + 1);
}

std::string peerStateLabel(const StatusPeerInfo& peer) {
    if (peer.ready)
        return "ready";
    if (peer.connected)
        return "handshaking";
    if (peer.paired)
        return "offline";
    return "pairing";
}

std::string formatPeerListSummary(const std::vector<StatusPeerInfo>& peers) {
    std::ostringstream out;
    for (std::size_t i = 0; i < peers.size(); ++i) {
        if (i != 0)
            out << ", ";
        out << (peers[i].host.empty() ? peers[i].id : peers[i].host);
        if (!peers[i].address.empty())
            out << " (" << peers[i].address << ")";
    }
    return out.str();
}

}

ControlFields parseControlFields(const Bytes& response) {
    ControlFields fields;
    for (const auto& token : splitWhitespace(trim(response))) {
        const auto equals = token.find('=');
        if (equals != std::string::npos && equals != 0)
            fields[token.substr(0, equals)] = token.substr(equals + 1);
    }
    return fields;
}

std::vector<StatusPeerInfo> parseStatusPeers(const Bytes& response) {
    const auto fields = parseControlFields(response);
    std::vector<StatusPeerInfo> peers;
    const auto count = std::clamp(parseInt(controlField(fields, "peerCount", "0")).value_or(0), 0, 8);
    for (int index = 0; index < count; ++index) {
        const auto prefix = "peer" + std::to_string(index) + ".";
        StatusPeerInfo peer;
        peer.id = controlField(fields, prefix + "id", "");
        Bytes hostname;
        if (decodeControlHex(controlField(fields, prefix + "hostHex", ""), &hostname) &&
            hostname.find_first_of("\n\r") == Bytes::npos) {
            peer.host = std::move(hostname);
        } else {
            peer.host = controlField(fields, prefix + "host", "");
        }
        peer.address = controlField(fields, prefix + "address", "");
        peer.channel = controlField(fields, prefix + "channel", "unknown");
        peer.connection = controlField(fields, prefix + "connection", "0");
        peer.horizontalSide = controlField(fields, prefix + "horizontalSide", "");
        peer.paired = controlFlag(fields, prefix + "paired");
        peer.connected = controlFlag(fields, prefix + "connected");
        peer.ready = controlFlag(fields, prefix + "ready");
        peer.enabled = controlFlag(fields, prefix + "enabled");
        const auto framesText = controlField(fields, prefix + "sessionFrames", "0");
        std::from_chars(framesText.data(), framesText.data() + framesText.size(), peer.sessionFrames);
        peer.clipboardPending = controlFlag(fields, prefix + "clipboardPending");
        peer.clipboardFormat = controlField(fields, prefix + "clipboardFormat", "");
        peers.push_back(std::move(peer));
    }
    return peers;
}

std::optional<StatusPeerInfo> resolveStatusPeer(const std::vector<StatusPeerInfo>& peers, std::string_view selector,
                                                bool preferReady, std::string* error) {
    if (peers.empty()) {
        if (error)
            *error = "no paired peers available";
        return std::nullopt;
    }
    const std::string query = trim(std::string(selector));
    if (query.empty()) {
        if (peers.size() == 1)
            return peers.front();
        if (preferReady) {
            std::vector<const StatusPeerInfo*> readyPeers;
            for (const auto& peer : peers)
                if (peer.ready)
                    readyPeers.push_back(&peer);
            if (readyPeers.size() == 1)
                return *readyPeers.front();
        }
        if (error)
            *error = "multiple peers configured; specify one of: " + formatPeerListSummary(peers);
        return std::nullopt;
    }

    const std::string lowered = lower(query);
    std::vector<const StatusPeerInfo*> matches;
    auto tryMatch = [&](auto predicate) -> std::optional<StatusPeerInfo> {
        matches.clear();
        for (const auto& peer : peers)
            if (predicate(peer))
                matches.push_back(&peer);
        if (matches.size() == 1)
            return *matches.front();
        return std::nullopt;
    };

    if (auto exactId = tryMatch([&](const StatusPeerInfo& peer) { return peer.id == query; }))
        return exactId;
    if (auto exactIp = tryMatch([&](const StatusPeerInfo& peer) { return peer.address == query; }))
        return exactIp;
    if (auto exactHost = tryMatch([&](const StatusPeerInfo& peer) { return lower(peer.host) == lowered; }))
        return exactHost;
    if (auto idPrefix =
            tryMatch([&](const StatusPeerInfo& peer) { return !peer.id.empty() && peer.id.starts_with(lowered); }))
        return idPrefix;
    if (matches.size() > 1) {
        if (error)
            *error = "ambiguous peer '" + query + "'; use full hostname, IP, or peer-id";
        return std::nullopt;
    }
    if (const auto channelNumber = parseInt(query)) {
        if (auto byEasySwitch = tryMatch([&](const StatusPeerInfo& peer) {
                const auto parsed = parseInt(peer.channel);
                return parsed && *parsed + 1 == *channelNumber;
            }))
            return byEasySwitch;
    }
    if (error)
        *error = "unknown peer '" + query + "'; available: " + formatPeerListSummary(peers);
    return std::nullopt;
}

bool parseControlSize(const ControlFields& fields, const std::string& key, std::uint64_t maximum, std::uint64_t* size) {
    const auto it = fields.find(key);
    if (it == fields.end())
        return false;
    const auto parsed = parseInt(it->second);
    if (!parsed || *parsed < 0 || std::cmp_greater(*parsed, maximum))
        return false;
    if (size != nullptr)
        *size = static_cast<std::uint64_t>(*parsed);
    return true;
}

bool decodeControlHex(const std::string& hex, Bytes* data) {
    if (data == nullptr || !isHexString(hex))
        return false;
    bool ok = false;
    Bytes decoded = hexToBytes(hex, &ok);
    if (!ok || bytesToHex(decoded) != lower(hex))
        return false;
    *data = std::move(decoded);
    return true;
}

std::string formatHumanStatus(const Bytes& response) {
    const auto fields = parseControlFields(response);
    if (controlField(fields, "protocolVersion") == "2" && controlField(fields, "capabilities") == "multi-peer") {
        std::ostringstream out;
        const auto peers = parseStatusPeers(response);
        const std::string rawLocalChannel = controlField(fields, "flowChannel");
        const std::string mouseLocal = controlField(fields, "flowMouseLocal", "unknown");
        out << "Flow: " << (controlFlag(fields, "flowEnabled") ? "on" : "paused") << "  |  Local: Channel "
            << easySwitchChannelLabel(rawLocalChannel) << " (slot " << rawLocalChannel << ")"
            << "  |  Mouse: "
            << (mouseLocal == "1"   ? "here"
                : mouseLocal == "0" ? "remote"
                                    : "unknown")
            << '\n';
        out << "Advertising: " << (controlFlag(fields, "advertising") ? "active" : "off") << '\n';
        if (peers.empty())
            out << "Peers: none (run `logi-flow-cli pair` to add a computer)\n";
        for (const auto& peer : peers) {
            out << "  " << (peer.host.empty() ? "unknown" : peer.host) << " ("
                << (peer.address.empty() ? "unknown" : peer.address) << ")  Channel "
                << easySwitchChannelLabel(peer.channel) << "  [" << peerStateLabel(peer);
            if (!peer.enabled)
                out << ", disabled";
            out << "]";
            if (!peer.horizontalSide.empty())
                out << "  side=" << peer.horizontalSide;
            if (peer.sessionFrames > 0)
                out << "  frames=" << peer.sessionFrames;
            if (peer.clipboardPending)
                out << "  clipboard=pending" << (peer.clipboardFormat.empty() ? "" : "(" + peer.clipboardFormat + ")");
            out << '\n';
            out << "    id=" << peer.id << "  connection=" << peer.connection << '\n';
        }
        return out.str();
    }
    const bool connected = controlFlag(fields, "connected");
    const bool hasReady = fields.contains("ready");
    const bool ready = hasReady ? controlFlag(fields, "ready") : connected;
    std::ostringstream out;
    out << "Daemon: running\n"
        << "Flow: " << (!connected ? "waiting for peer" : (ready ? "connected" : "handshaking")) << "\n"
        << "Pairing: " << (controlFlag(fields, "paired") ? "paired" : "not paired") << "\n";

    const std::string peer = controlField(fields, "peer", "");
    const std::string peerAddress = controlField(fields, "peerAddress", "");
    if (peer.empty() && peerAddress.empty())
        out << "Peer: none\n";
    else {
        out << "Peer: " << (peer.empty() ? "unknown" : peer);
        if (!peerAddress.empty())
            out << " (" << peerAddress << ")";
        out << "\n";
    }

    out << "Flow channel: " << controlField(fields, "flowChannel");
    const std::string flowSlot = controlField(fields, "flowSlot", "");
    if (!flowSlot.empty())
        out << " (slot " << flowSlot << ")";
    out << "\nPeer channel: " << controlField(fields, "peerChannel") << "\n"
        << "Advertising: " << (controlFlag(fields, "advertising") ? "active" : "off");
    if (controlFlag(fields, "pairing"))
        out << " (pairing)";
    out << "\n";

    if (controlFlag(fields, "clipboardPending")) {
        out << "Clipboard: pending";
        const std::string format = controlField(fields, "clipboardFormat", "");
        const std::string id = controlField(fields, "clipboardId", "");
        if (!format.empty())
            out << " " << format;
        if (!id.empty())
            out << " (id " << id << ")";
        out << "\n";
    } else {
        out << "Clipboard: idle\n";
    }
    out << "Session: " << controlField(fields, "sessionFrames", "0") << " frame(s)";
    const std::string keyId = controlField(fields, "sessionKeyId", "");
    if (!keyId.empty())
        out << ", key " << keyId;
    out << "\n";
    return out.str();
}

std::string formatJsonStatus(const Bytes& response) {
    const auto fields = parseControlFields(response);
    const auto peers = parseStatusPeers(response);
    const auto localSlot = parseInt(controlField(fields, "flowChannel", "-1"));
    const std::string mouseLocal = controlField(fields, "flowMouseLocal", "unknown");
    std::ostringstream out;
    out << "{\n"
        << "  \"daemon\": \"running\",\n"
        << "  \"flowEnabled\": " << (controlFlag(fields, "flowEnabled") ? "true" : "false") << ",\n"
        << "  \"localSlot\": " << (localSlot ? std::to_string(*localSlot) : "null") << ",\n"
        << "  \"localChannel\": " << (localSlot ? std::to_string(*localSlot + 1) : "null") << ",\n"
        << "  \"mouseLocal\": "
        << (mouseLocal == "1"   ? "true"
            : mouseLocal == "0" ? "false"
                                : "null")
        << ",\n"
        << "  \"advertising\": " << (controlFlag(fields, "advertising") ? "true" : "false") << ",\n"
        << "  \"peers\": [";
    for (std::size_t i = 0; i < peers.size(); ++i) {
        const auto& peer = peers[i];
        const auto peerSlot = parseInt(peer.channel);
        out << (i == 0 ? "\n" : ",\n") << "    {\n"
            << "      \"id\": " << jq(peer.id) << ",\n"
            << "      \"host\": " << jq(peer.host) << ",\n"
            << "      \"address\": " << jq(peer.address) << ",\n"
            << "      \"slot\": " << (peerSlot ? std::to_string(*peerSlot) : "null") << ",\n"
            << "      \"channel\": " << (peerSlot ? std::to_string(*peerSlot + 1) : "null") << ",\n"
            << "      \"state\": " << jq(peerStateLabel(peer)) << ",\n"
            << "      \"paired\": " << (peer.paired ? "true" : "false") << ",\n"
            << "      \"connected\": " << (peer.connected ? "true" : "false") << ",\n"
            << "      \"ready\": " << (peer.ready ? "true" : "false") << ",\n"
            << "      \"enabled\": " << (peer.enabled ? "true" : "false") << ",\n"
            << "      \"horizontalSide\": " << (peer.horizontalSide.empty() ? "null" : jq(peer.horizontalSide)) << ",\n"
            << "      \"connection\": " << jq(peer.connection) << ",\n"
            << "      \"sessionFrames\": " << peer.sessionFrames << ",\n"
            << "      \"clipboardPending\": " << (peer.clipboardPending ? "true" : "false") << "\n"
            << "    }";
    }
    out << (peers.empty() ? "]\n}\n" : "\n  ]\n}\n");
    return out.str();
}

bool parseClipboardChunk(const Bytes& response, const std::string& expectedType, const std::string& clipboardId,
                         std::uint64_t expectedOffset, std::uint64_t expectedTotalSize, Bytes* chunk,
                         std::string* error) {
    const auto fail = [error]() {
        if (error != nullptr)
            *error = "invalid clipboard chunk response";
        return false;
    };
    if (chunk == nullptr)
        return fail();
    chunk->clear();
    if (expectedType.empty() || clipboardId.empty() || expectedTotalSize > kMaxClipboardTransferBytes ||
        expectedOffset >= expectedTotalSize)
        return fail();

    const auto fields = parseControlFields(response);
    const auto type = fields.find("type");
    const auto id = fields.find("clipboardId");
    const auto hex = fields.find("hex");
    std::uint64_t offset = 0;
    std::uint64_t totalSize = 0;
    Bytes decoded;
    if (!startsWith(response, "ok") || type == fields.end() || type->second != expectedType || id == fields.end() ||
        id->second != clipboardId || hex == fields.end() ||
        !parseControlSize(fields, "offset", kMaxClipboardTransferBytes, &offset) ||
        !parseControlSize(fields, "totalSize", kMaxClipboardTransferBytes, &totalSize) || offset != expectedOffset ||
        totalSize != expectedTotalSize || offset > totalSize || !decodeControlHex(hex->second, &decoded) ||
        decoded.empty() || decoded.size() > kClipboardChunkBytes || decoded.size() > totalSize - offset) {
        return fail();
    }

    *chunk = std::move(decoded);
    if (error != nullptr)
        error->clear();
    return true;
}

std::string makeClipboardAckRequest(const std::string& clipboardId) {
    return "clipboard ack clipboardId=" + clipboardId + "\n";
}

bool isClipboardAckSuccess(const Bytes& response) {
    const auto tokens = splitWhitespace(trim(response));
    return tokens.size() >= 3 && tokens[0] == "ok" && tokens[1] == "clipboard" && tokens[2] == "acknowledged";
}

}
