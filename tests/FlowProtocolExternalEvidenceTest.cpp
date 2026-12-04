// Optional read-only checks against existing external decrypted fixtures.
#include "logi/flow/lib/FlowProtocol.hpp"
#include "logi/flow/lib/PlaintextPacket.hpp"

#include "fixtures/SettingsCounterEvidence.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>
#include <regex>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
namespace flow = logi::flow::lib;
using flow::Bytes;

void require(bool condition, const std::string& message) {
    if (!condition)
        throw std::runtime_error(message);
}

struct SummaryEntry {
    int frame = 0;
    int plaintextLength = 0;
    int packetOffset = -1;
    std::string packetClass;
    std::filesystem::path plaintextPath;
    std::string source;
    int sourcePort = 0;
    std::string destination;
    int destinationPort = 0;
};

Bytes readFileBytes(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    require(bool(in), "cannot read existing fixture: " + path.string());
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::optional<std::string> stringField(std::string_view object, std::string_view name) {
    const std::regex pattern("\"" + std::string(name) + "\"\\s*:\\s*\"([^\"]*)\"");
    std::match_results<std::string_view::const_iterator> match;
    if (!std::regex_search(object.begin(), object.end(), match, pattern))
        return std::nullopt;
    return std::string(match[1].first, match[1].second);
}

std::optional<int> intField(std::string_view object, std::string_view name) {
    const std::regex pattern("\"" + std::string(name) + "\"\\s*:\\s*(-?\\d+)");
    std::match_results<std::string_view::const_iterator> match;
    if (!std::regex_search(object.begin(), object.end(), match, pattern))
        return std::nullopt;
    return std::stoi(std::string(match[1].first, match[1].second));
}

std::filesystem::path resolveExtractedRoot() {
    const std::filesystem::path configuredRoot = LOGI_EXTRACTED_ROOT;
    for (const auto& candidate : {configuredRoot, configuredRoot / "ReverseEngineering"}) {
        if (std::filesystem::exists(candidate / "decrypted/flow172_to_27_actions_20260525_1631/summary.json"))
            return candidate;
    }
    return configuredRoot;
}

std::vector<SummaryEntry> loadSummary(const std::filesystem::path& summaryPath) {
    const std::string summary = readFileBytes(summaryPath);
    std::vector<SummaryEntry> entries;
    std::size_t cursor = 0;
    while ((cursor = summary.find('{', cursor)) != std::string::npos) {
        const auto end = summary.find("\n  }", cursor);
        if (end == std::string::npos)
            break;
        const std::string_view object(summary.data() + cursor, end - cursor + 4);
        cursor = end + 4;
        if (!std::regex_search(object.begin(), object.end(), std::regex("\"decrypted\"\\s*:\\s*true")))
            continue;
        auto frame = intField(object, "frame");
        auto length = intField(object, "plaintextLength");
        auto offset = intField(object, "packetOffset");
        auto klass = stringField(object, "packetClass");
        auto path = stringField(object, "plaintextPath");
        if (!frame || !length || !offset || !klass || !path)
            continue;
        for (char& c : *path) {
            if (c == '\\')
                c = '/';
        }
        entries.push_back({*frame, *length, *offset, *klass, *path, stringField(object, "src").value_or(""),
                           intField(object, "sport").value_or(0), stringField(object, "dst").value_or(""),
                           intField(object, "dport").value_or(0)});
    }
    return entries;
}

void checkSettingsCounterEvidence() {
    const auto root = resolveExtractedRoot();
    auto check = [&](const settings_evidence::Packet& expected) {
        const auto entries = loadSummary(root / expected.summary);
        require(std::count_if(entries.begin(), entries.end(),
                              [&](const auto& entry) { return entry.frame == expected.frame; }) == 1,
                "counter evidence frame is missing or ambiguous");
        const auto entry = std::find_if(entries.begin(), entries.end(),
                                        [&](const auto& entry) { return entry.frame == expected.frame; });
        require(entry->plaintextPath == expected.plaintext && entry->source == expected.source &&
                    entry->sourcePort == expected.sourcePort && entry->destination == expected.destination &&
                    entry->destinationPort == expected.destinationPort,
                "Settings counter evidence source/destination or plaintext provenance changed");
        const auto plaintext = readFileBytes(root / entry->plaintextPath);
        require(plaintext.size() == static_cast<std::size_t>(entry->plaintextLength),
                "Settings counter evidence plaintext length mismatch");
        const auto outer = flow::parsePlaintextFarsPacket(plaintext);
        require(outer.parsed() && outer.klass() == "DeviceDataPacket", "counter evidence outer packet mismatch");
        std::string innerClass;
        flow::Bytes payload;
        std::string error;
        // Outer plaintext already exists. Only the canonical bootstrap key is
        // needed for the nested Settings frame; no captured session keys used.
        require(flow::decryptInnerDeviceData(outer.payload(), flow::hexToBytes(flow::kBootstrapKeyIdHex),
                                             flow::hexToBytes(flow::kBootstrapKeyHex), &innerClass, &payload, &error),
                "Settings counter evidence inner authentication failed: " + error);
        require(innerClass == "SettingsPacket" && payload == flow::hexToBytes(expected.payloadHex),
                "embedded Settings counter fixture differs from authenticated existing evidence");
        require(flow::settingsCounterFromPayload(payload, 0) == expected.counter &&
                    flow::readU32BeAt(payload, 8) == expected.channel,
                "Settings counter evidence decoded header mismatch");
    };
    for (const auto& packet : settings_evidence::reconciliation)
        check(packet);
    for (const auto& packet : settings_evidence::increment)
        check(packet);
    for (const auto& packet : settings_evidence::nonAdjacent)
        check(packet);
    std::cout << "checked eight Settings counter/correction packets with TCP endpoint provenance\n";
}

void checkEvidence() {
    const auto root = resolveExtractedRoot();
    const auto entries = loadSummary(root / "decrypted/flow172_to_27_actions_20260525_1631/summary.json");
    require(!entries.empty(), "summary did not contain decrypted plaintext entries");
    std::map<std::string, int> classCounts;
    std::map<std::string, int> globalCounts;
    for (const auto& entry : entries) {
        const Bytes plaintext = readFileBytes(root / entry.plaintextPath);
        const std::string label = "frame " + std::to_string(entry.frame);
        require(static_cast<int>(plaintext.size()) == entry.plaintextLength, label + " length mismatch");
        require(flow::plaintextPacketOffset(plaintext) == entry.packetOffset, label + " offset mismatch");
        const Bytes body = plaintext.substr(static_cast<std::size_t>(entry.packetOffset));
        auto packet = flow::parseFarsPacketResult(body);
        require(bool(packet), label + " Result parser failed");
        require(packet.value().klass == entry.packetClass, label + " class mismatch");
        std::string legacyClass;
        Bytes legacyPayload;
        require(flow::parseFarsPacket(body, &legacyClass, &legacyPayload), label + " legacy parser failed");
        require(legacyClass == packet.value().klass && legacyPayload == packet.value().payload,
                label + " legacy parser diverged");
        if (packet.value().klass == "GlobalDataPacket") {
            auto global = flow::parseGlobalDataPayloadResult(packet.value().payload);
            require(bool(global), label + " GlobalData parser failed");
            std::string innerClass;
            Bytes innerPayload;
            std::string owner;
            require(flow::parseGlobalDataPayload(packet.value().payload, &innerClass, &innerPayload, &owner),
                    label + " legacy GlobalData parser failed");
            require(owner == global.value().ownerHostName && innerClass == global.value().inner.klass &&
                        innerPayload == global.value().inner.payload,
                    label + " GlobalData parsers diverged");
            ++globalCounts[global.value().inner.klass];
        }
        ++classCounts[packet.value().klass];
    }
    require(entries.size() >= 20, "too few extracted packets checked");
    require(classCounts["HeartbeatPacket"] > 0 && classCounts["DeviceDataPacket"] > 0 &&
                classCounts["GlobalDataPacket"] > 0 && globalCounts["SetOwnerPacket"] > 0,
            "external fixture packet coverage missing");

    bool ok = false;
    std::string error;
    const Bytes keyId = flow::hexToBytes(flow::kBootstrapKeyIdHex, &ok, &error);
    require(ok && keyId.size() == 32, "bootstrap key id decode failed: " + error);
    const Bytes key = flow::hexToBytes(flow::kBootstrapKeyHex, &ok, &error);
    require(ok && key.size() == 32, "bootstrap key decode failed: " + error);
    const Bytes plaintext = readFileBytes(root / entries.front().plaintextPath);
    const Bytes bytes = flow::buildMarconiFrame(keyId, key, plaintext, &error);
    require(!bytes.empty(), "buildMarconiFrame failed: " + error);
    flow::Frame frame;
    require(flow::parseMarconiFrame(bytes, &frame, &error), "parseMarconiFrame failed: " + error);
    require(frame.nonce.size() == flow::kAesGcmNonceBytes, "unexpected nonce length");
    Bytes decrypted;
    require(flow::decryptAesGcm(frame, key, &decrypted, &error), "decryptAesGcm failed: " + error);
    require(decrypted == plaintext, "frame round trip changed plaintext");
    std::cout << "checked " << entries.size() << " external plaintext packets across " << classCounts.size()
              << " classes\n";
}
}  // namespace

int main() {
    try {
        checkEvidence();
        checkSettingsCounterEvidence();
    } catch (const std::exception& error) {
        std::cerr << "external evidence test failed: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
