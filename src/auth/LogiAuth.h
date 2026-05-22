#ifndef LOGI_AUTH_H
#define LOGI_AUTH_H

#include <QObject>
#include <QString>
#include <QNetworkAccessManager>
#include <QTimer>

namespace logi {

class OAuthServer; // forward declaration

/// Logitech account authentication via PKCE OAuth2 against id.logi.com.
///
/// Flow:
/// 1. Generate PKCE code_verifier + code_challenge (S256)
/// 2. Open browser to id.logi.com/authorize with code_challenge
/// 3. Start local HTTP server to capture callback with auth code
/// 4. Exchange code + code_verifier for tokens at id.logi.com/token
/// 5. Store access_token, refresh_token, id_token
/// 6. Refresh tokens before expiry
class LogiAuth : public QObject {
    Q_OBJECT

public:
    explicit LogiAuth(QObject *parent = nullptr);
    ~LogiAuth();

    bool isLoggedIn() const { return m_loggedIn; }
    QString accessToken() const { return m_accessToken; }
    QString refreshToken() const { return m_refreshToken; }
    QString idToken() const { return m_idToken; }
    QString userEmail() const { return m_email; }
    QString userName() const { return m_displayName; }

    /// Start the PKCE OAuth2 login flow (opens browser).
    void login();

    /// Logout and clear stored tokens.
    void logout();

    /// Refresh the access token using the refresh token.
    void refreshAccessToken();

    /// Check if the current access token is still valid.
    bool isTokenValid() const;

signals:
    void loginChanged(bool loggedIn);
    void loginError(const QString &error);
    void tokensRefreshed();

private:
    void onAuthCodeReceived(const QString &code, const QString &state);
    void exchangeCodeForTokens(const QString &code);
    void onTokenResponse(const QJsonObject &tokens);
    void onTokenError(const QString &error);
    void scheduleTokenRefresh();
    void clearTokens();
    void fetchUserInfo();
    QString generateState();
    QString generateCodeVerifier();
    QString generateCodeChallenge(const QString &verifier);

    // OAuth2 config
    static constexpr const char *AUTH_BASE = "https://id.logi.com";
    static constexpr const char *AUTHORIZE_PATH = "/authorize";
    static constexpr const char *TOKEN_PATH = "/oauth/token";
    static constexpr const char *USERINFO_PATH = "/userinfo";
    static constexpr const char *CLIENT_ID = "logioptionsplus";
    static constexpr const char *REDIRECT_PORT = "29188";
    static constexpr const char *SCOPE = "openid profile email offline_access";
    static constexpr const char *AUDIENCE = "https://api.logitech.io";

    QString m_state;
    QString m_codeVerifier;
    QString m_codeChallenge;

    // Tokens
    QString m_accessToken;
    QString m_refreshToken;
    QString m_idToken;
    int m_tokenExpiresIn = 0;
    QDateTime m_tokenExpiry;

    // User info
    QString m_email;
    QString m_displayName;
    QString m_pictureUrl;

    bool m_loggedIn = false;
    QNetworkAccessManager m_nam;
    QTimer m_refreshTimer;

    OAuthServer *m_callbackServer = nullptr;
};

} // namespace logi

#endif // LOGI_AUTH_H