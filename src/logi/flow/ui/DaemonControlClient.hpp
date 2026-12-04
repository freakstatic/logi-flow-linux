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

class DaemonControlClient : public QObject {
public:
    static constexpr int kMaxResponseBytes = 2 * 1024 * 1024;
    using Completion = std::function<void(DaemonControlReply)>;

    explicit DaemonControlClient(QObject* parent = nullptr) : QObject(parent) {}
    void send(const QString& command, quint16 port, int timeoutMs, Completion completion);
};

}
