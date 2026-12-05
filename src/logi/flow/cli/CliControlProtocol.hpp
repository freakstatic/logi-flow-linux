#pragma once

#include "logi/flow/cli/CliTypes.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace logi::flow::cli {

using ControlFields = std::map<std::string, std::string>;

struct StatusPeerInfo {
    std::string id;
    std::string host;
    std::string address;
    std::string channel;
    std::string connection;
    std::string horizontalSide;
    bool paired{false};
    bool connected{false};
    bool ready{false};
    bool enabled{true};
    std::uint64_t sessionFrames{0};
    bool clipboardPending{false};
    std::string clipboardFormat;
};

[[nodiscard]] ControlFields parseControlFields(const Bytes& response);
[[nodiscard]] std::vector<StatusPeerInfo> parseStatusPeers(const Bytes& response);
[[nodiscard]] std::optional<StatusPeerInfo> resolveStatusPeer(const std::vector<StatusPeerInfo>& peers,
                                                              std::string_view selector, bool preferReady,
                                                              std::string* error);
[[nodiscard]] bool parseControlSize(const ControlFields& fields, const std::string& key, std::uint64_t maximum,
                                    std::uint64_t* size);
[[nodiscard]] bool decodeControlHex(const std::string& hex, Bytes* data);
[[nodiscard]] std::string formatHumanStatus(const Bytes& response);
[[nodiscard]] std::string formatJsonStatus(const Bytes& response);

[[nodiscard]] bool parseClipboardChunk(const Bytes& response, const std::string& expectedType,
                                       const std::string& clipboardId, std::uint64_t expectedOffset,
                                       std::uint64_t expectedTotalSize, Bytes* chunk, std::string* error);

[[nodiscard]] std::string makeClipboardAckRequest(const std::string& clipboardId);
[[nodiscard]] bool isClipboardAckSuccess(const Bytes& response);

}
