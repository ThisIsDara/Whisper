#pragma once

// The pure half of the Kick OAuth 2.1 authorization-code + PKCE flow: no
// QObject, no QNetworkAccessManager, no I/O. Every value transform the flow
// needs lives here so TestAuth links it without a GUI event loop.
//
// ISOLATION RULE (the same one KickRest.cpp states): this file's .cpp is one
// of the only two homes of Kick host strings in the app. `auth/`, `chat/`,
// and `qml/` never name a Kick host; they consume these builders, endpoints
// and parsers instead.

#include <QByteArray>
#include <QString>
#include <QUrl>

#include <optional>

namespace whisper::kick {

// The token endpoint's parsed success body. expiresInSeconds is normalized
// from the wire's number-or-string `expires_in`.
struct TokenResponse
{
    QString accessToken;
    QString refreshToken;
    QString tokenType;
    QString scope;
    qint64 expiresInSeconds = 0;
};

// POST /oauth/token/introspect's data object.
struct IntrospectInfo
{
    bool active = false;
    QString scope;
    qint64 expUnixSeconds = 0;
};

// GET /public/v1/users (the authenticated caller) — deliberately no email
// field: the app never renders, logs or persists the account email.
struct UserProfile
{
    qint64 userId = 0;
    QString name;
    QString avatarUrl;
};

class KickAuth
{
public:
    // RFC 7636 §4.1: 32 CSPRNG bytes, base64url, trailing '=' omitted
    // (43 characters — inside the 43..128 range).
    static QString generateVerifier();

    // RFC 7636 §4.2: BASE64URL(SHA256(ASCII(verifier))), unpadded.
    static QString challengeFor(const QString &verifier);

    // The authorize URL, with the sacrificial `redirect=127.0.0.1` parameter
    // placed BEFORE `redirect_uri` (Kick's NextJS rewrites only the first
    // 127.0.0.1 it sees — RESEARCH Pattern 1).
    static QUrl buildAuthorizeUrl(const QString &clientId, const QString &redirectUri,
                                  const QString &scope, const QString &state,
                                  const QString &challenge);

    // application/x-www-form-urlencoded bodies (QUrlQuery, FullyEncoded).
    static QByteArray buildCodeExchangeBody(const QString &code, const QString &clientId,
                                            const QString &clientSecret,
                                            const QString &redirectUri,
                                            const QString &verifier);
    static QByteArray buildRefreshBody(const QString &refreshToken, const QString &clientId,
                                       const QString &clientSecret);

    // Lenient parsers: any missing or ill-typed field yields nullopt rather
    // than a half-populated credential.
    static std::optional<TokenResponse> parseTokenResponse(const QByteArray &body);
    static std::optional<IntrospectInfo> parseIntrospectResponse(const QByteArray &body);
    static std::optional<UserProfile> parseUserProfileBody(const QByteArray &body);

    // ── Endpoint accessors — the .cpp is their ONLY home ──────────────────
    static QUrl authorizeEndpoint();
    static QUrl tokenEndpoint();
    static QUrl introspectEndpoint();
    static QUrl revokeEndpoint();
    static QUrl usersEndpoint();

    // The scopes the phase needs: read the account, read channel state, post
    // chat, moderate messages and users (RESEARCH scope table).
    static QString defaultScope();
};

} // namespace whisper::kick
