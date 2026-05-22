#include "auth/LogiAuth.h"
#include "auth/OAuthServer.h"

#include <QNetworkReply>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUrlQuery>
#include <QDesktopServices>
#include <QRandomGenerator>
#include <QCryptographicHash>
#include <QSettings>
#include <QDebug>

namespace logi {

LogiAuth::LogiAuth(QObject *parent)
    : QObject(parent)
{
    // Load stored tokens
    QSettings settings;
    m_accessToken = settings.value("auth/access_token").toString();
    m_refreshToken = settings.value("auth/refresh_token").toString();
    m_idToken = settings.value("auth/id_token").toString();
    m_email = settings.value("auth/email").toString();
    m_displayName = settings.value("auth/displayName").toString();

    // Check if we have a valid session
    if (!m_accessToken.isEmpty()) {
        m_loggedIn = true;
        scheduleTokenRefresh();
    }

    connect(&m_refreshTimer, &QTimer::timeout, this, &LogiAuth::refreshAccessToken);
}

LogiAuth::~LogiAuth()
{
    if (m_callbackServer)
        delete m_callbackServer;
}

void LogiAuth::login()
{
    // Generate PKCE parameters
    m_state = generateState();
    m_codeVerifier = generateCodeVerifier();
    m_codeChallenge = generateCodeChallenge(m_codeVerifier);

    // Start local callback server
    if (m_callbackServer) {
        m_callbackServer->deleteLater();
    }
    m_callbackServer = new OAuthServer(this);
    if (!m_callbackServer->start(REDIRECT_PORT)) {
        emit loginError(tr("Failed to start callback server on port %1").arg(REDIRECT_PORT));
        return;
    }
    connect(m_callbackServer, &OAuthServer::authCodeReceived,
            this, &LogiAuth::onAuthCodeReceived);

    // Build authorization URL
    QUrl authUrl(QString("%1%2").arg(AUTH_BASE, AUTHORIZE_PATH));
    QUrlQuery query;
    query.addQueryItem("response_type", "code");
    query.addQueryItem("client_id", CLIENT_ID);
    query.addQueryItem("redirect_uri", QString("http://127.0.0.1:%1/callback").arg(REDIRECT_PORT));
    query.addQueryItem("scope", SCOPE);
    query.addQueryItem("audience", AUDIENCE);
    query.addQueryItem("state", m_state);
    query.addQueryItem("code_challenge", m_codeChallenge);
    query.addQueryItem("code_challenge_method", "S256");
    authUrl.setQuery(query);

    qInfo() << "Opening browser for Logitech SSO login";
    QDesktopServices::openUrl(authUrl);
}

void LogiAuth::logout()
{
    clearTokens();
    m_loggedIn = false;
    emit loginChanged(false);
    qInfo() << "Logged out";
}

void LogiAuth::refreshAccessToken()
{
    if (m_refreshToken.isEmpty()) {
        logout();
        return;
    }

    QNetworkRequest request(QUrl(QString("%1%2").arg(AUTH_BASE, TOKEN_PATH)));
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/x-www-form-urlencoded");

    QUrlQuery params;
    params.addQueryItem("grant_type", "refresh_token");
    params.addQueryItem("refresh_token", m_refreshToken);
    params.addQueryItem("client_id", CLIENT_ID);

    auto *reply = m_nam.post(request, params.toString(QUrl::FullyEncoded).toUtf8());
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            qWarning() << "Token refresh failed:" << reply->errorString();
            // If refresh token is expired, force re-login
            if (reply->error() == QNetworkReply::AuthenticationRequiredError) {
                logout();
            }
            return;
        }

        QJsonParseError err;
        auto doc = QJsonDocument::fromJson(reply->readAll(), &err);
        if (err.error != QJsonParseError::NoError) {
            qWarning() << "Token refresh parse error:" << err.errorString();
            return;
        }

        onTokenResponse(doc.object());
        emit tokensRefreshed();
        qInfo() << "Access token refreshed";
    });
}

bool LogiAuth::isTokenValid() const
{
    if (m_accessToken.isEmpty()) return false;
    if (!m_tokenExpiry.isValid()) return true; // unknown expiry, assume valid
    return QDateTime::currentDateTime() < m_tokenExpiry;
}

void LogiAuth::onAuthCodeReceived(const QString &code, const QString &state)
{
    if (state != m_state) {
        emit loginError(tr("Invalid state parameter — possible CSRF attack"));
        return;
    }

    // Stop the callback server
    if (m_callbackServer) {
        m_callbackServer->stop();
    }

    exchangeCodeForTokens(code);
}

void LogiAuth::exchangeCodeForTokens(const QString &code)
{
    QNetworkRequest request(QUrl(QString("%1%2").arg(AUTH_BASE, TOKEN_PATH)));
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/x-www-form-urlencoded");

    QUrlQuery params;
    params.addQueryItem("grant_type", "authorization_code");
    params.addQueryItem("code", code);
    params.addQueryItem("client_id", CLIENT_ID);
    params.addQueryItem("redirect_uri", QString("http://127.0.0.1:%1/callback").arg(REDIRECT_PORT));
    params.addQueryItem("code_verifier", m_codeVerifier);

    qInfo() << "Exchanging auth code for tokens...";
    auto *reply = m_nam.post(request, params.toString(QUrl::FullyEncoded).toUtf8());
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            onTokenError(reply->errorString());
            return;
        }

        QJsonParseError err;
        auto doc = QJsonDocument::fromJson(reply->readAll(), &err);
        if (err.error != QJsonParseError::NoError) {
            onTokenError(tr("Invalid token response: %1").arg(err.errorString()));
            return;
        }

        onTokenResponse(doc.object());

        // Fetch user info
        fetchUserInfo();

        m_loggedIn = true;
        emit loginChanged(true);
        qInfo() << "Login successful:" << m_email;
    });
}

void LogiAuth::onTokenResponse(const QJsonObject &tokens)
{
    m_accessToken = tokens["access_token"].toString();
    m_refreshToken = tokens.value("refresh_token").toString(m_refreshToken);
    m_idToken = tokens.value("id_token").toString();
    m_tokenExpiresIn = tokens.value("expires_in").toInt(3600);
    m_tokenExpiry = QDateTime::currentDateTime().addSecs(m_tokenExpiresIn - 60); // 1min buffer

    // Persist tokens
    QSettings settings;
    settings.setValue("auth/access_token", m_accessToken);
    settings.setValue("auth/refresh_token", m_refreshToken);
    settings.setValue("auth/id_token", m_idToken);

    scheduleTokenRefresh();
}

void LogiAuth::onTokenError(const QString &error)
{
    qWarning() << "Token error:" << error;
    emit loginError(error);
    clearTokens();
    m_loggedIn = false;
    emit loginChanged(false);
}

void LogiAuth::scheduleTokenRefresh()
{
    m_refreshTimer.start((m_tokenExpiresIn - 120) * 1000); // 2min before expiry
}

void LogiAuth::clearTokens()
{
    m_accessToken.clear();
    m_refreshToken.clear();
    m_idToken.clear();
    m_tokenExpiresIn = 0;
    m_tokenExpiry = QDateTime();
    m_email.clear();
    m_displayName.clear();
    m_pictureUrl.clear();

    QSettings settings;
    settings.remove("auth");
}

QString LogiAuth::generateState()
{
    return generateCodeVerifier(); // same random generation
}

QString LogiAuth::generateCodeVerifier()
{
    // PKCE code verifier: 43-128 chars of [A-Z] [a-z] [0-9] - . _ ~
    const char chars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~";
    QString result;
    result.reserve(128);
    for (int i = 0; i < 128; ++i) {
        result += chars[QRandomGenerator::global()->bounded(static_cast<int>(sizeof(chars) - 1))];
    }
    return result;
}

QString LogiAuth::generateCodeChallenge(const QString &verifier)
{
    // S256: BASE64URL(SHA256(verifier))
    QByteArray hash = QCryptographicHash::hash(verifier.toUtf8(), QCryptographicHash::Sha256);
    return QString::fromUtf8(hash.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
}

void LogiAuth::fetchUserInfo()
{
    if (m_accessToken.isEmpty()) return;

    QNetworkRequest request(QUrl(QString("%1%2").arg(AUTH_BASE, USERINFO_PATH)));
    request.setRawHeader("Authorization", QString("Bearer %1").arg(m_accessToken).toUtf8());

    auto *reply = m_nam.get(request);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            qWarning() << "Failed to fetch user info:" << reply->errorString();
            return;
        }

        QJsonParseError err;
        auto doc = QJsonDocument::fromJson(reply->readAll(), &err);
        if (err.error != QJsonParseError::NoError) return;

        auto obj = doc.object();
        m_email = obj["email"].toString();
        m_displayName = obj["name"].toString();
        if (m_displayName.isEmpty())
            m_displayName = obj["given_name"].toString() + " " + obj["family_name"].toString();
        m_pictureUrl = obj["picture"].toString();

        QSettings settings;
        settings.setValue("auth/email", m_email);
        settings.setValue("auth/displayName", m_displayName);
    });
}

} // namespace logi