#include "logi/flow/cli/CliControlProtocol.hpp"

#include "logi/flow/cli/CliCommon.hpp"

#include <algorithm>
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

}  // namespace

ControlFields parseControlFields(const Bytes& response) {
    ControlFields fields;
    for (const auto& token : splitWhitespace(trim(response))) {
        const auto equals = token.find('=');
        if (equals != std::string::npos && equals != 0)
            fields[token.substr(0, equals)] = token.substr(equals + 1);
    }
    return fields;
}

bool parseControlSize(const ControlFields& fields, const std::string& key, std::uint64_t maximum, std::uint64_t* size) {
    const auto it = fields.find(key);
    if (it == fields.end())
        return false;
    const auto parsed = parseInt(it->second);
    if (!parsed || *parsed < 0 || static_cast<std::uint64_t>(*parsed) > maximum)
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
        const auto count = parseInt(controlField(fields, "peerCount")).value_or(0);
        out << "Daemon: running (multi-peer)\nFlow channel: " << controlField(fields, "flowChannel") << '\n';
        out << "Advertising: " << (controlFlag(fields, "advertising") ? "active" : "off") << '\n';
        if (count == 0)
            out << "Peers: none\n";
        for (int index = 0; index < std::clamp(count, 0, 2); ++index) {
            const auto prefix = "peer" + std::to_string(index) + ".";
            Bytes hostname;
            if (!decodeControlHex(controlField(fields, prefix + "hostHex", ""), &hostname) ||
                hostname.find_first_of("\n\r") != Bytes::npos)
                hostname = controlField(fields, prefix + "host");
            out << "Peer: " << (hostname.empty() ? "unknown" : hostname) << " ("
                << controlField(fields, prefix + "address") << "), channel " << controlField(fields, prefix + "channel")
                << ", "
                << (controlFlag(fields, prefix + "ready")       ? "ready"
                    : controlFlag(fields, prefix + "connected") ? "handshaking"
                    : controlFlag(fields, prefix + "paired")    ? "offline"
                                                                : "pairing")
                << ", " << (controlFlag(fields, prefix + "enabled") ? "enabled" : "disabled")
                << "\n  peer-id=" << controlField(fields, prefix + "id")
                << " connection=" << controlField(fields, prefix + "connection") << '\n';
        }
        return out.str();
    }
    const bool connected = controlFlag(fields, "connected");
    const bool hasReady = fields.find("ready") != fields.end();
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

}  // namespace logi::flow::cli
