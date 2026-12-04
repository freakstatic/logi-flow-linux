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

[[nodiscard]] ControlExchangeResult readControlResponse(int fd, int timeoutMs);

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

[[nodiscard]] bool controlRoundTrip(const std::string& host, int port, const Bytes& request, Bytes& response,
                                    std::ostream& err);

}
