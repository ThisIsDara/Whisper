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

    // ── Self-hosted relay helpers (proxy mode) ───────────────────────────
    // The single validation owner for WHISPER_PROXY_URL: trims surrounding
    // whitespace and returns an empty string for a blank value, a non-http(s)
    // scheme, or a URL carrying a query or fragment; otherwise the base with
    // trailing '/' characters stripped. A path prefix is preserved, so
    // https://relay.example/auth stays intact.
    static QString normalizedProxyBaseUrl(const QString &raw);

    // The proxy authorize URL. Unlike buildAuthorizeUrl it NEVER sends a
    // client_id and NEVER sends the sacrificial `redirect` parameter — the
    // relay adds both, and the client never holds the Kick client id (D-01).
    static QUrl buildProxyAuthorizeUrl(const QString &proxyBase, const QString &redirectUri,
                                       const QString &scope, const QString &state,
                                       const QString &challenge);

    // <proxyBase>/oauth/token and <proxyBase>/oauth/refresh, joined through a
    // helper that tolerates a trailing slash and preserves a path prefix.
    static QUrl proxyTokenEndpoint(const QString &proxyBase);
    static QUrl proxyRefreshEndpoint(const QString &proxyBase);

    // Compact JSON bodies carrying only the client-side grant material. No
    // client_id, no client_secret, no grant_type: the relay owns those.
    static QByteArray buildProxyCodeExchangeBody(const QString &code,
                                                 const QString &redirectUri,
                                                 const QString &verifier);
    static QByteArray buildProxyRefreshBody(const QString &refreshToken);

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
