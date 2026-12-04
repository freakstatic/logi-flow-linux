#pragma once

#include "logi/flow/cli/SocketUtil.hpp"

namespace logi::flow::cli {

inline constexpr std::size_t kMaxControlLineBytes = std::size_t{2} * 1024 * 1024;

struct ControlTimeouts {
    int connectMs = 2000;
    int writeMs = 1000;
    int readMs = 3000;
};

enum class ControlExchangeStatus {
    Complete,
    ConnectFailed,
    WriteFailed,
    ReadFailed
};

struct ControlExchangeResult {
    ControlExchangeStatus status = ControlExchangeStatus::ReadFailed;
    Bytes response;
    [[nodiscard]] bool complete() const { return status == ControlExchangeStatus::Complete; }
};

// Existing local-client response policy: first newline (including it), or a
// nonempty EOF; 2 MiB cap and one total read deadline. Not a Flow tunnel reader.
[[nodiscard]] ControlExchangeResult readControlResponse(int fd, int timeoutMs);

// One request/connection. Keep the owner alive for the required connection
// lifetime: commandControl intentionally retains its initial socket while
// clipboard pulls or advertise-status polling open their own short-lived ones.
// Budgets are per phase, not a newly introduced combined exchange deadline.
class LocalControlClient {
public:
    LocalControlClient(const std::string& host, int port, ControlTimeouts timeouts, std::ostream& connectDiagnostics);
    [[nodiscard]] ControlExchangeResult exchange(const Bytes& request);
    void reportFailure(const ControlExchangeResult& result, std::ostream& out) const;

private:
    std::string _host;
    int _port;
    ControlTimeouts _timeouts;
    UniqueFd _socket;
    int _connect_error;
};

// Clipboard chunk/ack convenience bridge with the historical longer read budget.
[[nodiscard]] bool controlRoundTrip(const std::string& host, int port, const Bytes& request, Bytes& response,
                                    std::ostream& err);

}  // namespace logi::flow::cli
