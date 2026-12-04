#include "logi/flow/cli/FlowOwnership.hpp"
#include "logi/flow/cli/HidppReply.hpp"

#include <iostream>
#include <stdexcept>

namespace {
void require(bool value, const char* message) {
    if (!value)
        throw std::runtime_error(message);
}
}  // namespace

int main() {
    try {
        using logi::flow::cli::FlowOwnership;
        using logi::flow::cli::matchesHidppReply;
        using logi::flow::lib::Bytes;
        require(matchesHidppReply(Bytes("\x11\xff\x09\x08\x03\x00\x00", 7), 255, 9, 8),
                "matching mouse reply rejected");
        require(!matchesHidppReply(Bytes("\x11\xff\x09\x00\x03\x00\x00", 7), 255, 9, 8),
                "mouse notification accepted as a query reply");
        require(!matchesHidppReply(Bytes("\x11\x01\x09\x08\x03\x00\x00", 7), 255, 9, 8),
                "another device's reply accepted as ownership evidence");
        require(matchesHidppReply(Bytes("\x11\xff\xff\x09\x08\x01", 6), 255, 9, 8), "correlated HID++ error discarded");
        FlowOwnership owner;
        owner.beginSession();
        require(!owner.known() && !owner.pendingLocalClaim(), "connection claimed ownership");
        owner.observeMouse(std::nullopt, 0);
        require(!owner.pendingLocalClaim(), "failed mouse probe claimed ownership");
        owner.observeMouse(1, 0);
        require(!owner.known() && !owner.pendingLocalClaim(), "remote slot invented peer owner");
        owner.observeRemote({"linux", 2, "windows", 1});
        require(owner.host() == "windows" && owner.os() == 1 && !owner.pendingLocalClaim(),
                "peer ownership was echoed/overwritten");
        owner.observeMouse(0, 0);
        const auto claim = owner.localClaim("linux");
        require(owner.pendingLocalClaim() && claim.previousHostName == "windows" && claim.previousOs == 1 &&
                    claim.currentHostName == "linux" && claim.currentOs == 2,
                "local transition lost previous owner/OS");
        owner.commitLocalClaim("linux");
        owner.observeMouse(0, 0);
        require(!owner.pendingLocalClaim(), "steady local mouse produced repeated owner claims");
        owner.observeRemote({"linux", 2, "windows", 1});
        owner.observeMouse(0, 0);
        require(owner.host() == "windows" && !owner.pendingLocalClaim(), "steady observation stole peer ownership");
        owner.observeMouse(std::nullopt, 0);
        require(owner.host() == "windows", "timeout cleared the known owner");
        owner.observeMouse(0, 0);
        require(owner.pendingLocalClaim(), "mouse return failed to originate local claim");
        owner.beginSession();
        require(owner.host() == "windows" && !owner.pendingLocalClaim(), "reconnect clobbered global owner");
        owner.observeRemote({"windows", 1, "", 0});
        require(owner.known() && owner.host().empty() && owner.os() == 0, "empty native owner rejected");
        std::cout << "Flow ownership tests passed\n";
    } catch (const std::exception& ex) {
        std::cerr << ex.what() << '\n';
        return 1;
    }
}
