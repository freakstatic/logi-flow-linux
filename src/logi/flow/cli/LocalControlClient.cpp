#include "logi/flow/cli/LocalControlClient.hpp"

#include "logi/flow/cli/CliCommon.hpp"

#include <array>
#include <cerrno>
#include <ostream>
#include <system_error>
#include <utility>

namespace logi::flow::cli {

ControlExchangeResult readControlResponse(int fd, int timeoutMs) {
    ControlExchangeResult result;
    if (fd < 0)
        return result;
    const auto started = Clock::now();
    std::array<char, 8192> buffer{};
    while (result.response.size() < kMaxControlLineBytes) {
        const int remaining = timeoutMs - static_cast<int>(elapsedMs(started));
        if (remaining <= 0 || !fdReadable(fd, remaining))
            return result;
        const ssize_t count = recv(fd, buffer.data(), buffer.size(), 0);
        if (count > 0) {
            if (static_cast<std::size_t>(count) > kMaxControlLineBytes - result.response.size())
                return result;
            result.response.append(buffer.data(), static_cast<std::size_t>(count));
            const auto newline = result.response.find('\n');
            if (newline != Bytes::npos) {
                result.response.resize(newline + 1);
                result.status = ControlExchangeStatus::Complete;
                return result;
            }
            continue;
        }
        if (count == 0) {
            if (!result.response.empty())
                result.status = ControlExchangeStatus::Complete;
            return result;
        }
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
            continue;
        return result;
    }
    return result;
}

LocalControlClient::LocalControlClient(const std::string& host, int port, ControlTimeouts timeouts,
                                     std::ostream& connectDiagnostics)
    : host_(host), port_(port), timeouts_(timeouts),
      socket_(connectTcp(host, static_cast<std::uint16_t>(port), timeouts.connectMs, connectDiagnostics)),
      connectError_(socket_ ? 0 : errno) {}

ControlExchangeResult LocalControlClient::exchange(const Bytes& request) {
    if (!socket_)
        return {ControlExchangeStatus::ConnectFailed, {}};
    if (!writeAll(socket_.get(), request, timeouts_.writeMs))
        return {ControlExchangeStatus::WriteFailed, {}};
    return readControlResponse(socket_.get(), timeouts_.readMs);
}

void LocalControlClient::reportFailure(const ControlExchangeResult& result, std::ostream& out) const {
    switch (result.status) {
    case ControlExchangeStatus::Complete:
        break;
    case ControlExchangeStatus::ConnectFailed:
        out << "failed to connect to control " << host_ << ":" << port_ << ": "
            << std::error_code(connectError_, std::generic_category()).message() << "\n";
        break;
    case ControlExchangeStatus::WriteFailed:
        out << "failed to write control request\n";
        break;
    case ControlExchangeStatus::ReadFailed:
        out << "control command timed out or returned an oversized response\n";
        break;
    }
}

bool controlRoundTrip(const std::string& host, int port, const Bytes& request, Bytes& response, std::ostream& err) {
    LocalControlClient client(host, port, {.readMs = 10000}, err);
    auto result = client.exchange(request);
    if (!result.complete()) {
        client.reportFailure(result, err);
        return false;
    }
    response = std::move(result.response);
    return true;
}

}  // namespace logi::flow::cli
