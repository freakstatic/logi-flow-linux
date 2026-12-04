#pragma once

#include "logi/flow/cli/ControlReply.hpp"
#include "logi/flow/cli/SocketUtil.hpp"

#include <sys/socket.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <functional>
#include <poll.h>
#include <string>
#include <vector>

namespace logi::flow::cli {

// One newline-terminated command per connection. Keep partial requests and
// replies between event-loop iterations: a stalled local client must not stop
// Flow heartbeats. The bound includes the terminating newline.
class ControlInput {
public:
    static constexpr std::size_t kMaxRequestBytes = std::size_t{2} * 1024 * 1024;
    using Clock = std::chrono::steady_clock;

    bool addClient(UniqueFd fd, Clock::time_point now = Clock::now()) {
        if (!fd || _clients.size() >= kMaxClients)
            return false;
        _clients.push_back({std::move(fd), {}, {}, 0, now, now, false});
        return true;
    }

    bool hasPendingReplies() const {
        return std::ranges::any_of(_clients, [](const Client& client) { return client.pending.has_value(); });
    }

    void pollDescriptors(std::vector<pollfd>& out) const {
        for (const auto& client : _clients) {
            if (!client.fd)
                continue;
            short events = 0;
            if (!client.complete)
                events |= POLLIN;
            else if (!client.pending && client.sent < client.reply.size())
                events |= POLLOUT;
            if (events != 0)
                out.push_back({client.fd.get(), events, 0});
        }
    }

    void process(int listener, const std::function<ControlReply(const std::string&)>& dispatch,
                 Clock::time_point now = Clock::now()) {
        if (listener >= 0) {
            for (std::size_t i = 0; i < kMaxClients && _clients.size() < kMaxClients; ++i) {
                UniqueFd fd(acceptPending(listener));
                if (!fd)
                    break;
                addClient(std::move(fd), now);
            }
        }
        // Also bound work for a continuously writing client within one poll.
        std::size_t budget = kMaxRequestBytes;
        for (auto& client : _clients) {
            if (!client.pending && now - client.started >= std::chrono::seconds(10)) {
                client.fd.reset();
                continue;
            }
            if (!client.complete && now - client.lastProgress >= std::chrono::seconds(2)) {
                client.reply = "error incomplete control request\n";
                client.complete = true;
            }
            std::array<char, 4096> buffer{};
            while (!client.complete && budget != 0) {
                const ssize_t n = recv(client.fd.get(), buffer.data(), std::min(buffer.size(), budget), MSG_DONTWAIT);
                if (n < 0 && errno == EINTR)
                    continue;
                if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                    break;
                if (n <= 0) {
                    client.reply = "error incomplete control request\n";
                    client.complete = true;
                    break;
                }
                budget -= static_cast<std::size_t>(n);
                client.lastProgress = now;
                const auto previousSize = client.request.size();
                client.request.append(buffer.data(), static_cast<std::size_t>(n));
                const auto newline = client.request.find('\n', previousSize);
                if (client.request.size() > kMaxRequestBytes ||
                    (client.request.size() == kMaxRequestBytes && newline == std::string::npos)) {
                    client.reply = "error control request too large\n";
                    client.complete = true;
                } else if (newline != std::string::npos) {
                    if (client.request.find_first_not_of("\r\n\t ", newline + 1) != std::string::npos)
                        client.reply = "error expected one control command\n";
                    else {
                        auto response = dispatch(client.request.substr(0, newline));
                        if (auto* pending = std::get_if<PendingControlReply>(&response))
                            client.pending = std::move(*pending);
                        else
                            client.reply = std::move(std::get<Bytes>(response));
                    }
                    client.complete = true;
                }
            }
            if (!client.complete)
                continue;
            client.request.clear();
            if (client.pending) {
                if (now >= client.pending->expiresAt) {
                    client.reply = "error control operation timed out\n";
                    client.pending.reset();
                    client.started = now;
                } else if (auto response = client.pending->poll(now)) {
                    client.reply = std::move(*response);
                    client.pending.reset();
                    // Long scans get the same bounded send window as immediate replies.
                    client.started = now;
                } else {
                    continue;
                }
            }
            // Never use the blocking Flow write helper for local responses.
            if (client.sent < client.reply.size()) {
                const ssize_t n = send(client.fd.get(), client.reply.data() + client.sent,
                                       client.reply.size() - client.sent, MSG_DONTWAIT | MSG_NOSIGNAL);
                if (n > 0)
                    client.sent += static_cast<std::size_t>(n);
                else if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR))
                    client.fd.reset();
            }
            if (client.sent == client.reply.size())
                client.fd.reset();
        }
        std::erase_if(_clients, [](const Client& client) { return !client.fd; });
    }

private:
    static constexpr std::size_t kMaxClients = 16;
    struct Client {
        UniqueFd fd;
        std::string request;
        Bytes reply;
        std::size_t sent;
        Clock::time_point started;
        Clock::time_point lastProgress;
        bool complete;
        std::optional<PendingControlReply> pending{};
    };
    std::vector<Client> _clients;
};

}  // namespace logi::flow::cli
