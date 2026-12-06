#pragma once

#include "logi/flow/lib/session/FlowSession.hpp"

#include <string_view>

namespace logi::flow::session {

struct GroupHandoff {
    std::string peerId;
    std::uint64_t connection{0};
    std::uint64_t request{0};
    bool pending{false};
    Clock::time_point deadline{};

    [[nodiscard]] bool allowsIncoming(std::string_view peer, std::optional<bool> mouseLocal) const {
        return peerId == peer || (!pending && (request == 0 || mouseLocal == true));
    }

    void begin(std::string_view peer, std::uint64_t generation, std::uint64_t tag, Clock::time_point now) {
        *this = {std::string(peer), generation, tag, true, now + std::chrono::seconds(5)};
    }

    void incoming(std::string_view peer, std::uint64_t generation) { *this = {std::string(peer), generation}; }

    void acknowledge(std::string_view peer, std::uint64_t generation, std::uint64_t tag) {
        if (peerId == peer && connection == generation && request == tag)
            pending = false;
    }

    [[nodiscard]] bool expire(Clock::time_point now) {
        if (!pending || now < deadline)
            return false;
        pending = false;
        return true;
    }
};

}
