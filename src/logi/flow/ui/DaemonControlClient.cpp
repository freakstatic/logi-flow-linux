#include "logi/flow/ui/DaemonControlClient.hpp"

#include <QTcpSocket>
#include <QTimer>

#include <memory>
#include <utility>

namespace logi::flow::ui {

void DaemonControlClient::send(const QString& command, quint16 port, int timeoutMs, Completion completion) {
    struct Request {
        QByteArray response;
        bool completed = false;
        bool overflow = false;
    };
    auto request = std::make_shared<Request>();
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
    const auto finish = [socket, request, command, completion = std::move(completion)](bool success) {
        if (std::exchange(request->completed, true))
            return;
        const auto text = QString::fromUtf8(request->response).trimmed();
        const bool valid = success && !request->overflow && !text.isEmpty();
        socket->abort();
        socket->deleteLater();
        completion({command, text, valid});
    };
    connect(socket, &QTcpSocket::connected, this, [socket, command] {
        socket->write(command.toUtf8());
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
