#pragma once

#include <QObject>
#include <QString>

#include <functional>

namespace logi::flow::ui {

struct DaemonControlReply {
    QString command;
    QString text;
    bool transportSucceeded = false;
};

// One bounded request per TCP connection. Completion is delivered exactly once;
// callers own command semantics and stale-request/generation policy.
class DaemonControlClient : public QObject {
public:
    static constexpr int kMaxResponseBytes = 2 * 1024 * 1024;
    using Completion = std::function<void(DaemonControlReply)>;

    explicit DaemonControlClient(QObject* parent = nullptr) : QObject(parent) {}
    void send(const QString& command, quint16 port, int timeoutMs, Completion completion);
};

}  // namespace logi::flow::ui
