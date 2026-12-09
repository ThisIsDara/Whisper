#include "kick/KickAuth.h"

#include "util/JsonNumbers.h"

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QRandomGenerator>
#include <QStringList>
#include <QUrlQuery>

#include <cstring>

namespace whisper::kick {

namespace {

// ── Endpoint strings — the ONLY home of Kick host URLs for identity ──────
// The standing isolation rule (KickRest.cpp:35 owns the chat/lookup hosts):
// every id.kick.com / api.kick.com literal in the identity flow lives here.
// Nothing in auth/, chat/ or qml/ names a Kick host.
QUrl authorizeUrl()
{
    return QUrl(QStringLiteral("https://id.kick.com/oauth/authorize"));
}

QUrl tokenUrl()
{
    return QUrl(QStringLiteral("https://id.kick.com/oauth/token"));
}

QUrl introspectUrl()
{
    return QUrl(QStringLiteral("https://id.kick.com/oauth/token/introspect"));
}

QUrl revokeUrl()
{
    return QUrl(QStringLiteral("https://id.kick.com/oauth/revoke"));
}

// GET /public/v1/users with no id parameter returns the authenticated user.
QUrl usersUrl()
{
    return QUrl(QStringLiteral("https://api.kick.com/public/v1/users"));
}

// Lenient integer reading — numbers on the wire, but never trust field
// types (KickRest.cpp:71's rule, mirrored here so identity parsing is the
// same discipline as every other Kick body).
std::optional<qint64> readInteger(const QJsonObject &object, const QString &key)
{
    return jsonInteger(object.value(key));
}

QString readString(const QJsonObject &object, const QString &key)
{
    const QJsonValue value = object.value(key);
    return value.isString() ? value.toString() : QString();
}

// `expires_in` appears as a number in real responses and as a string in
// Kick's own doc sample — accept both, defaulting to 0 (unknown).
qint64 readExpiresIn(const QJsonObject &object)
{
    if (const auto parsed = readInteger(object, QStringLiteral("expires_in"))) {
        return *parsed;
    }
    return 0;
}

QByteArray base64Url(const QByteArray &bytes)
{
    return bytes.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
}

// Join a relay base with a fixed endpoint path. The base is already
// normalized, but tolerate a trailing slash anyway and preserve any path
// prefix (e.g. https://relay.example/auth -> .../auth/oauth/token).
QUrl joinProxyEndpoint(const QString &proxyBase, const QString &suffix)
{
    QString base = proxyBase.trimmed();
    while (base.endsWith(QLatin1Char('/'))) {
        base.chop(1);
    }
    return QUrl(base + suffix, QUrl::StrictMode);
}

} // namespace

QString KickAuth::generateVerifier()
{
    QByteArray raw(32, Qt::Uninitialized);
    for (int word = 0; word < 8; ++word) {
        const quint32 value = QRandomGenerator::system()->generate();
        std::memcpy(raw.data() + word * 4, &value, sizeof(value));
    }
    return QString::fromLatin1(base64Url(raw));
}

QString KickAuth::challengeFor(const QString &verifier)
{
    const QByteArray digest =
        QCryptographicHash::hash(verifier.toLatin1(), QCryptographicHash::Sha256);
    return QString::fromLatin1(base64Url(digest));
}

QUrl KickAuth::buildAuthorizeUrl(const QString &clientId, const QString &redirectUri,
                                 const QString &scope, const QString &state,
                                 const QString &challenge)
{
    QUrl url = authorizeUrl();
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("response_type"), QStringLiteral("code"));
    query.addQueryItem(QStringLiteral("client_id"), clientId);
    // MUST precede redirect_uri: NextJS rewrites the FIRST 127.0.0.1 it sees,
    // so this sacrificial parameter absorbs the substitution.
    query.addQueryItem(QStringLiteral("redirect"), QStringLiteral("127.0.0.1"));
    query.addQueryItem(QStringLiteral("redirect_uri"), redirectUri);
    query.addQueryItem(QStringLiteral("scope"), scope);
    query.addQueryItem(QStringLiteral("state"), state);
    query.addQueryItem(QStringLiteral("code_challenge"), challenge);
    query.addQueryItem(QStringLiteral("code_challenge_method"), QStringLiteral("S256"));
    url.setQuery(query);
    return url;
}

QByteArray KickAuth::buildCodeExchangeBody(const QString &code, const QString &clientId,
                                           const QString &clientSecret,
                                           const QString &redirectUri,
                                           const QString &verifier)
{
    QUrlQuery form;
    form.addQueryItem(QStringLiteral("grant_type"), QStringLiteral("authorization_code"));
    form.addQueryItem(QStringLiteral("code"), code);
    form.addQueryItem(QStringLiteral("client_id"), clientId);
    form.addQueryItem(QStringLiteral("client_secret"), clientSecret);
    form.addQueryItem(QStringLiteral("redirect_uri"), redirectUri);
    form.addQueryItem(QStringLiteral("code_verifier"), verifier);
    return form.toString(QUrl::FullyEncoded).toUtf8();
}

QByteArray KickAuth::buildRefreshBody(const QString &refreshToken, const QString &clientId,
                                      const QString &clientSecret)
{
    QUrlQuery form;
    form.addQueryItem(QStringLiteral("grant_type"), QStringLiteral("refresh_token"));
    form.addQueryItem(QStringLiteral("refresh_token"), refreshToken);
    form.addQueryItem(QStringLiteral("client_id"), clientId);
    form.addQueryItem(QStringLiteral("client_secret"), clientSecret);
    return form.toString(QUrl::FullyEncoded).toUtf8();
}

QString KickAuth::normalizedProxyBaseUrl(const QString &raw)
{
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) {
        return QString();
    }
    const QUrl url(trimmed, QUrl::StrictMode);
    if (!url.isValid()) {
        return QString();
    }
    const QString scheme = url.scheme().toLower();
    if (scheme != QStringLiteral("http") && scheme != QStringLiteral("https")) {
        return QString();
    }
    if (url.host().isEmpty()) {
        return QString();
    }
    if (url.hasQuery() || url.hasFragment()) {
        return QString();
    }
    QString base = url.toString(QUrl::FullyEncoded);
    while (base.endsWith(QLatin1Char('/'))) {
        base.chop(1);
    }
    return base;
}

QUrl KickAuth::buildProxyAuthorizeUrl(const QString &proxyBase, const QString &redirectUri,
                                      const QString &scope, const QString &state,
                                      const QString &challenge)
{
    QUrl url = joinProxyEndpoint(proxyBase, QStringLiteral("/oauth/authorize"));
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("response_type"), QStringLiteral("code"));
    query.addQueryItem(QStringLiteral("redirect_uri"), redirectUri);
    query.addQueryItem(QStringLiteral("scope"), scope);
    query.addQueryItem(QStringLiteral("state"), state);
    query.addQueryItem(QStringLiteral("code_challenge"), challenge);
    query.addQueryItem(QStringLiteral("code_challenge_method"), QStringLiteral("S256"));
    url.setQuery(query);
    return url;
}

QUrl KickAuth::proxyTokenEndpoint(const QString &proxyBase)
{
    return joinProxyEndpoint(proxyBase, QStringLiteral("/oauth/token"));
}

QUrl KickAuth::proxyRefreshEndpoint(const QString &proxyBase)
{
    return joinProxyEndpoint(proxyBase, QStringLiteral("/oauth/refresh"));
}

QByteArray KickAuth::buildProxyCodeExchangeBody(const QString &code,
                                                const QString &redirectUri,
                                                const QString &verifier)
{
    QJsonObject body;
    body.insert(QStringLiteral("code"), code);
    body.insert(QStringLiteral("redirect_uri"), redirectUri);
    body.insert(QStringLiteral("code_verifier"), verifier);
    return QJsonDocument(body).toJson(QJsonDocument::Compact);
}

QByteArray KickAuth::buildProxyRefreshBody(const QString &refreshToken)
{
    QJsonObject body;
    body.insert(QStringLiteral("refresh_token"), refreshToken);
    return QJsonDocument(body).toJson(QJsonDocument::Compact);
}

std::optional<TokenResponse> KickAuth::parseTokenResponse(const QByteArray &body)
{
    const QJsonDocument document = QJsonDocument::fromJson(body);
    if (!document.isObject()) {
        return std::nullopt;
    }
    const QJsonObject root = document.object();
    const QString accessToken = readString(root, QStringLiteral("access_token"));
    if (accessToken.isEmpty()) {
        return std::nullopt;
    }
    TokenResponse tokens;
    tokens.accessToken = accessToken;
    tokens.refreshToken = readString(root, QStringLiteral("refresh_token"));
    tokens.tokenType = readString(root, QStringLiteral("token_type"));
    tokens.scope = readString(root, QStringLiteral("scope"));
    tokens.expiresInSeconds = readExpiresIn(root);
    return tokens;
}

std::optional<IntrospectInfo> KickAuth::parseIntrospectResponse(const QByteArray &body)
{
    const QJsonDocument document = QJsonDocument::fromJson(body);
    if (!document.isObject()) {
        return std::nullopt;
    }
    const QJsonObject root = document.object();
    const QJsonValue dataValue = root.value(QStringLiteral("data"));
    const QJsonObject data = dataValue.isObject() ? dataValue.toObject() : root;
    if (!data.contains(QStringLiteral("active"))) {
        return std::nullopt; // an introscope answer without `active` is not one
    }
    IntrospectInfo info;
    info.active = data.value(QStringLiteral("active")).toBool(false);
    info.scope = readString(data, QStringLiteral("scope"));
    info.expUnixSeconds = readInteger(data, QStringLiteral("exp")).value_or(0);
    return info;
}

std::optional<UserProfile> KickAuth::parseUserProfileBody(const QByteArray &body)
{
    const QJsonDocument document = QJsonDocument::fromJson(body);
    if (!document.isObject()) {
        return std::nullopt;
    }
    const QJsonObject root = document.object();
    QJsonObject profile = root;
    const QJsonValue dataValue = root.value(QStringLiteral("data"));
    if (dataValue.isArray()) {
        const QJsonArray rows = dataValue.toArray();
        if (rows.isEmpty() || !rows.first().isObject()) {
            return std::nullopt;
        }
        profile = rows.first().toObject();
    } else if (dataValue.isObject()) {
        profile = dataValue.toObject();
    }

    const auto userId = readInteger(profile, QStringLiteral("user_id"));
    const QString name = readString(profile, QStringLiteral("name"));
    if (!userId || *userId <= 0 || name.isEmpty()) {
        return std::nullopt;
    }
    UserProfile user;
    user.userId = *userId;
    user.name = name;
    user.avatarUrl = readString(profile, QStringLiteral("profile_picture"));
    return user;
}

QUrl KickAuth::authorizeEndpoint()
{
    return authorizeUrl();
}

QUrl KickAuth::tokenEndpoint()
{
    return tokenUrl();
}

QUrl KickAuth::introspectEndpoint()
{
    return introspectUrl();
}

QUrl KickAuth::revokeEndpoint()
{
    return revokeUrl();
}

QUrl KickAuth::usersEndpoint()
{
    return usersUrl();
}

QString KickAuth::defaultScope()
{
    return QStringLiteral(
        "user:read channel:read chat:write moderation:ban moderation:chat_message:manage");
}

} // namespace whisper::kick
