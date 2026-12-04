#pragma once

#include "logi/flow/cli/CliTypes.hpp"

#include <cstdint>
#include <iosfwd>
#include <optional>
#include <string>
#include <vector>

namespace logi::flow::cli {

struct Peer {
    std::string address;
    std::uint16_t port = 0;
    std::string hostName;
    std::optional<std::uint32_t> flowChannel;
    std::string packetClass;
    std::string keyId;
    int packetSize = 0;
};

[[nodiscard]] std::vector<Peer> scanPeers(const std::string& bindAddress, const std::string& broadcastAddress,
                                          int timeoutMs, bool active, std::ostream& err);

void printPeers(const std::vector<Peer>& peers, bool asJson, bool debug, std::ostream& out);

[[nodiscard]] std::string peersControlReply(const std::vector<Peer>& peers, bool debug);

int commandScan(const Args& args, std::ostream& out, std::ostream& err);

}
