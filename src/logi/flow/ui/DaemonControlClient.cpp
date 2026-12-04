#include "logi/flow/ui/DaemonControlClient.hpp"

#include <QTcpSocket>
#include <QTimer>

#include <memory>
#include <utility>

namespace logi::flow::ui {

void DaemonControlClient::send(const QString& command, quint16 port, int timeoutMs, Completion completion) {
    if (port == 0 || timeoutMs <= 0) {
        if (completion)
            completion({command, {}, false});
        return;
    }
    struct Request {
        QString command;
        QByteArray response;
        Completion completion;
        bool completed = false;
        bool overflow = false;
    };
    auto request = std::make_shared<Request>(Request{command, {}, std::move(completion), false, false});
    auto* socket = new QTcpSocket(this);
    // Bound Qt's socket buffer as well as our accumulated response.
    socket->setReadBufferSize(kMaxResponseBytes + 1);
    const auto appendAvailable = [socket, request] {
        if (request->completed)
            return;
        const auto incoming = socket->readAll();
        if (incoming.size() > kMaxResponseBytes - request->response.size()) {
            request->overflow = true;
            return;
        }
        request->response.append(incoming);
    };
    const auto finish = [socket, request](bool success) {
        if (std::exchange(request->completed, true))
            return;
        const auto text = QString::fromUtf8(request->response).trimmed();
        const bool valid = success && !request->overflow && !text.isEmpty();
        socket->abort();
        socket->deleteLater();
        auto done = std::exchange(request->completion, {});
        if (done)
            done({request->command, text, valid});
    };
    connect(socket, &QTcpSocket::connected, this, [socket, request] {
        const auto payload = request->command.toUtf8();
        if (socket->write(payload) != payload.size()) {
            socket->abort();
            return;
        }
        socket->flush();
    });
    connect(socket, &QTcpSocket::readyRead, this, [appendAvailable, request, finish] {
        if (request->completed)
            return;
        appendAvailable();
        if (request->overflow)
            finish(false);
    });
    connect(socket, &QTcpSocket::disconnected, this, [appendAvailable, finish, request] {
        if (request->completed)
            return;
        appendAvailable();
        finish(true);
    });
    connect(socket, &QAbstractSocket::errorOccurred, this, [finish](QAbstractSocket::SocketError error) {
        if (error != QAbstractSocket::RemoteHostClosedError)
            finish(false);
    });
    QTimer::singleShot(timeoutMs, socket, [finish] { finish(false); });
    socket->connectToHost(QStringLiteral("127.0.0.1"), port);
}

}  // namespace logi::flow::ui
