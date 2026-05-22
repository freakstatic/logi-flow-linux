#ifndef LOGI_OAUTH_SERVER_H
#define LOGI_OAUTH_SERVER_H

#include <QObject>
#include <QTcpServer>
#include <QTcpSocket>

namespace logi {

/// Minimal HTTP server to capture the OAuth2 callback on localhost.
/// Listens for the redirect, extracts the auth code and state,
/// then returns a "close this window" page to the browser.
class OAuthServer : public QObject {
    Q_OBJECT

public:
    explicit OAuthServer(QObject *parent = nullptr);
    ~OAuthServer();

    bool start(const QString &port);
    void stop();

signals:
    void authCodeReceived(const QString &code, const QString &state);

private slots:
    void onNewConnection();
    void onReadyRead();

private:
    QTcpServer m_server;
    QList<QTcpSocket*> m_sockets;
};

} // namespace logi

#endif // LOGI_OAUTH_SERVER_H