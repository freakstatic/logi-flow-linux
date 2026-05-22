#include "auth/OAuthServer.h"

#include <QUrlQuery>
#include <QDebug>

namespace logi {

OAuthServer::OAuthServer(QObject *parent)
    : QObject(parent)
{
    connect(&m_server, &QTcpServer::newConnection, this, &OAuthServer::onNewConnection);
}

OAuthServer::~OAuthServer()
{
    stop();
}

bool OAuthServer::start(const QString &port)
{
    if (!m_server.listen(QHostAddress::LocalHost, port.toUShort())) {
        qWarning() << "OAuth callback server failed to start:" << m_server.errorString();
        return false;
    }
    qInfo() << "OAuth callback server listening on port" << port;
    return true;
}

void OAuthServer::stop()
{
    for (auto *sock : m_sockets) {
        sock->disconnectFromHost();
        sock->deleteLater();
    }
    m_sockets.clear();
    m_server.close();
}

void OAuthServer::onNewConnection()
{
    auto *socket = m_server.nextPendingConnection();
    m_sockets.append(socket);
    connect(socket, &QTcpSocket::readyRead, this, &OAuthServer::onReadyRead);
    connect(socket, &QTcpSocket::disconnected, this, [this, socket]() {
        m_sockets.removeOne(socket);
        socket->deleteLater();
    });
}

void OAuthServer::onReadyRead()
{
    auto *socket = qobject_cast<QTcpSocket*>(sender());
    if (!socket) return;

    QByteArray data = socket->readAll();

    // Parse the HTTP request to extract the callback path
    // GET /callback?code=xxx&state=yyy HTTP/1.1
    int pathStart = data.indexOf(' ');
    if (pathStart < 0) return;
    int pathEnd = data.indexOf(' ', pathStart + 1);
    if (pathEnd < 0) return;

    QString path = QString::fromUtf8(data.mid(pathStart + 1, pathEnd - pathStart - 1));

    QUrl url(path);
    QUrlQuery query(url);

    QString code = query.queryItemValue("code");
    QString state = query.queryItemValue("state");
    QString error = query.queryItemValue("error");

    // Send response to browser
    QByteArray body;
    if (!error.isEmpty()) {
        body = QByteArrayLiteral(
            "<html><body><h2>Login failed</h2>"
            "<p>Error: ") + error.toUtf8() + QByteArrayLiteral("</p>"
            "<p>You can close this window.</p>"
            "</body></html>");
    } else if (!code.isEmpty()) {
        body = QByteArrayLiteral(
            "<html><body><h2>Login successful!</h2>"
            "<p>You can close this window and return to Logi Options.</p>"
            "</body></html>");
        emit authCodeReceived(code, state);
    } else {
        body = QByteArrayLiteral(
            "<html><body><h2>Unexpected response</h2>"
            "<p>No authorization code received.</p>"
            "</body></html>");
    }

    QByteArray response =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/html; charset=utf-8\r\n"
        "Content-Length: " + QByteArray::number(body.size()) + "\r\n"
        "Connection: close\r\n"
        "\r\n" + body;

    socket->write(response);
    socket->flush();
}

} // namespace logi