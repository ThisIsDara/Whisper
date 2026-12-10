#include "kick/KickWrite.h"

#include "util/ResponseSize.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QDebug>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QThread>
#include <QUrl>

#include <cmath>
#include <optional>

namespace whisper::kick {

namespace {

// One explicit per-request bound, mirroring KickRest::makeRequest's shape.
constexpr qint64 kWriteTimeoutMs = 10'000;
// The freeze capture is a human-invoked diagnostic; a little more patience
// than the interactive send path is fine, but still bounded.
constexpr qint64 kCaptureTimeoutMs = 20'000;
// Every write/moderation/capture answer is small; a bigger body is hostile.
constexpr qint64 kMaxResponseBytes = 8 * 1024 * 1024;

// D-12: the honest UA on EVERY call — never a browser impersonation.
QByteArray userAgent()
{
    return "Whisper/" + QCoreApplication::applicationVersion().toUtf8();
}

// ── Endpoint strings — api.kick.com / id.kick.com live ONLY in src/kick/ ──
QUrl sendUrl()
{
    return QUrl(QStringLiteral("https://api.kick.com/public/v1/chat"));
}

QUrl usersUrl()
{
    return QUrl(QStringLiteral("https://api.kick.com/public/v1/users"));
}

QUrl usersByIdUrl(qint64 userId)
{
    return QUrl(QStringLiteral("https://api.kick.com/public/v1/users?id=%1").arg(userId));
}

QUrl introspectUrl()
{
    return QUrl(QStringLiteral("https://id.kick.com/oauth/token/introspect"));
}

QUrl channelMeUrl(const QString &slug)
{
    return QUrl(QStringLiteral("https://kick.com/api/v2/channels/")
                + QString::fromLatin1(QUrl::toPercentEncoding(slug))
                + QStringLiteral("/me"));
}

// The first candidate the follow-state probe attempted (04-04) — it records an
// honest 404, which is the negative that sent 04-16 looking for the real route.
QUrl channelFollowerUrl(const QString &slug, qint64 userId)
{
    return QUrl(QStringLiteral("https://kick.com/api/v2/channels/")
                + QString::fromLatin1(QUrl::toPercentEncoding(slug))
                + QStringLiteral("/followers/%1").arg(userId));
}

// 04-16: the PROVEN follow route. Kick's own web API answers this anonymously
// with a top-level `following_since` (ISO-8601 UTC for a follower, empty for a
// non-follower, 404 for an unknown name); the path lookup is case-insensitive.
// Path segments are encoded so a username can never rewrite the route.
QUrl channelUserUrl(const QString &slug, const QString &username)
{
    return QUrl(QStringLiteral("https://kick.com/api/v2/channels/")
                + QString::fromLatin1(QUrl::toPercentEncoding(slug))
                + QStringLiteral("/users/")
                + QString::fromLatin1(QUrl::toPercentEncoding(username)));
}

// 04-04 moderation routes — api.kick.com lives only in src/kick/.
QUrl bansUrl()
{
    return QUrl(QStringLiteral("https://api.kick.com/public/v1/moderation/bans"));
}

QUrl deleteMessageUrl(const QString &uuid)
{
    // The message id is wire-supplied; encode it so a hostile payload cannot
    // append path segments or a query to the delete route.
    return QUrl(QStringLiteral("https://api.kick.com/public/v1/chat/")
                + QString::fromLatin1(QUrl::toPercentEncoding(uuid)));
}

QByteArray excerptOf(const QByteArray &body)
{
    return body.left(200);
}

QString networkErrorName(QNetworkReply::NetworkError error)
{
    switch (error) {
    case QNetworkReply::NoError:
        return QStringLiteral("NoError");
    case QNetworkReply::ConnectionRefusedError:
        return QStringLiteral("ConnectionRefused");
    case QNetworkReply::RemoteHostClosedError:
        return QStringLiteral("RemoteHostClosed");
    case QNetworkReply::HostNotFoundError:
        return QStringLiteral("HostNotFound");
    case QNetworkReply::TimeoutError:
        return QStringLiteral("Timeout");
    case QNetworkReply::OperationCanceledError:
        return QStringLiteral("OperationCanceled");
    case QNetworkReply::SslHandshakeFailedError:
        return QStringLiteral("SslHandshakeFailed");
    case QNetworkReply::AuthenticationRequiredError:
        return QStringLiteral("AuthenticationRequired");
    case QNetworkReply::UnknownNetworkError:
        return QStringLiteral("UnknownNetwork");
    default:
        return QStringLiteral("QtError%1").arg(static_cast<int>(error));
    }
}

int retryAfterSecondsOf(QNetworkReply *reply)
{
    const QByteArray raw = reply->rawHeader(QByteArrayLiteral("Retry-After"));
    bool ok = false;
    const int seconds = raw.toInt(&ok);
    return ok && seconds > 0 ? seconds : 0;
}

} // namespace

KickWrite::KickWrite(QObject *parent)
    : QObject(parent)
    , network_(new QNetworkAccessManager(this))
{
}

KickWrite::~KickWrite()
{
    close();
}

void KickWrite::setTokenProvider(std::function<QString()> provider)
{
    tokenProvider_ = std::move(provider);
}

QString KickWrite::token() const
{
    return tokenProvider_ ? tokenProvider_() : QString();
}

QNetworkReply *KickWrite::makeRequest(const QUrl &url, const QByteArray &verb,
                                      const QByteArray &contentType,
                                      const QByteArray &body, qint64 timeoutMs)
{
    Q_ASSERT(QThread::currentThread() == thread()); // GUI-thread-only

    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::UserAgentHeader, userAgent());
    request.setTransferTimeout(timeoutMs);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::NoLessSafeRedirectPolicy);

    // The bearer is read at call time, never cached: the controller refreshes
    // behind this seam and the NEXT request must carry the new token.
    const QString bearer = token();
    if (!bearer.isEmpty()) {
        request.setRawHeader(QByteArrayLiteral("Authorization"),
                             QByteArrayLiteral("Bearer ") + bearer.toUtf8());
    }

    QNetworkReply *reply = nullptr;
    if (verb == "GET") {
        reply = network_->get(request);
    } else {
        // sendCustomRequest for EVERY non-GET verb: Qt's body-less delete
        // helper cannot carry a body, and DELETE /moderation/bans requires one.
        request.setHeader(QNetworkRequest::ContentTypeHeader, contentType);
        reply = network_->sendCustomRequest(request, verb, body);
    }
    activeReplies_.insert(reply);
    guardResponseSize(reply, kMaxResponseBytes);
    return reply;
}

void KickWrite::retireReply(QNetworkReply *reply)
{
    activeReplies_.remove(reply);
    reply->deleteLater();
}

void KickWrite::close()
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (activeReplies_.isEmpty()) {
        return; // idempotent no-op
    }
    const QSet<QNetworkReply *> inFlight = activeReplies_;
    activeReplies_.clear();
    for (QNetworkReply *reply : inFlight) {
        // Drop the completion FIRST, then abort: no callback fires after
        // close() (the shutdown-race discipline KickRest::close uses).
        reply->disconnect(this);
        reply->abort();
        delete reply;
    }
}

// ── Pure helpers ─────────────────────────────────────────────────────────

QByteArray KickWrite::buildSendBody(const QString &content, UserId broadcasterUserId,
                                    const QString &replyToUuid)
{
    // Built with QJsonDocument only — no string concatenation (T-04-10).
    QJsonObject body;
    body.insert(QStringLiteral("content"), content);
    body.insert(QStringLiteral("type"), QStringLiteral("user"));
    body.insert(QStringLiteral("broadcaster_user_id"),
                static_cast<double>(broadcasterUserId.value));
    if (!replyToUuid.isEmpty()) {
        body.insert(QStringLiteral("reply_to_message_id"), replyToUuid);
    }
    return QJsonDocument(body).toJson(QJsonDocument::Compact);
}

std::optional<SendReceipt> KickWrite::parseSendResponse(const QByteArray &body)
{
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        return std::nullopt;
    }
    const QJsonObject data = document.object()
                                 .value(QStringLiteral("data"))
                                 .toObject();
    // is_sent must be TRUE: a false (or absent) flag means the server did not
    // accept the message, so nothing may be awaited — no pending entry, no
    // fake row (T-04-11).
    if (!data.value(QStringLiteral("is_sent")).toBool(false)) {
        return std::nullopt;
    }
    const QString messageId = data.value(QStringLiteral("message_id")).toString();
    if (messageId.isEmpty()) {
        return std::nullopt;
    }
    return SendReceipt{messageId};
}

std::optional<WriteError> KickWrite::classifyWriteFailure(
    int httpStatus, const QByteArray &body, QNetworkReply::NetworkError networkError,
    int retryAfterSeconds)
{
    // Success statuses are no-failure: nullopt. Callers normally check success
    // first, but a classify() on a 200/204 is well-defined rather than a lie.
    if (httpStatus == 200 || httpStatus == 204) {
        return std::nullopt;
    }

    // Transport-level failure (status 0) or a TLS-handshake refusal.
    if (httpStatus == 0 || networkError == QNetworkReply::SslHandshakeFailedError) {
        return WriteError{WriteFailure::Network, httpStatus,
                          QStringLiteral("transport failure (")
                              + networkErrorName(networkError) + QStringLiteral(")"),
                          excerptOf(body), 0};
    }
    if (httpStatus == 401) {
        return WriteError{WriteFailure::Unauthorized, httpStatus,
                          QStringLiteral("HTTP 401 — token stale or absent"),
                          excerptOf(body), 0};
    }
    if (httpStatus == 403) {
        return WriteError{WriteFailure::Forbidden, httpStatus,
                          QStringLiteral("HTTP 403 — not permitted"), excerptOf(body), 0};
    }
    if (httpStatus == 404) {
        return WriteError{WriteFailure::NotFound, httpStatus,
                          QStringLiteral("HTTP 404 — not found"), excerptOf(body), 0};
    }
    if (httpStatus == 429) {
        return WriteError{WriteFailure::RateLimited, httpStatus,
                          QStringLiteral("HTTP 429 — rate limited"), excerptOf(body),
                          retryAfterSeconds};
    }
    if (httpStatus == 400 || httpStatus == 422) {
        return WriteError{WriteFailure::InvalidRequest, httpStatus,
                          QStringLiteral("HTTP ") + QByteArray::number(httpStatus)
                              + QStringLiteral(" — invalid request"),
                          excerptOf(body), 0};
    }
    if (httpStatus >= 500) {
        return WriteError{WriteFailure::Server, httpStatus,
                          QStringLiteral("HTTP ") + QByteArray::number(httpStatus)
                              + QStringLiteral(" — server failure"),
                          excerptOf(body), 0};
    }
    if (httpStatus >= 400) {
        return WriteError{WriteFailure::InvalidRequest, httpStatus,
                          QStringLiteral("HTTP ") + QByteArray::number(httpStatus),
                          excerptOf(body), 0};
    }
    // 1xx/3xx that reached here: unexpected, non-retryable by policy.
    return WriteError{WriteFailure::Network, httpStatus,
                      QStringLiteral("unexpected HTTP status"), excerptOf(body), 0};
}

// ── 04-04: profile / role / follow-age parsers ───────────────────────────

std::optional<UserProfile> KickWrite::parseUserByIdBody(const QByteArray &body,
                                                        qint64 requestedUserId)
{
    // WR-04: a non-positive request is not a legal by-id lookup.
    if (requestedUserId <= 0) {
        return std::nullopt;
    }
    // Shape taken VERBATIM from src/tests/fixtures/phase4/user-by-id.json
    // (captured from GET /public/v1/users?id=): {data:[{user_id,name,
    // profile_picture,...}],message:"OK"}. This is NOT the self-profile
    // document — the reader is deliberately independent (no field inferred
    // from the /users answer). Only name, avatar and id leave here.
    const QJsonDocument document = QJsonDocument::fromJson(body);
    if (!document.isObject()) {
        return std::nullopt;
    }
    QJsonObject profile = document.object();
    const QJsonValue dataValue = profile.value(QStringLiteral("data"));
    if (dataValue.isArray()) {
        const QJsonArray rows = dataValue.toArray();
        if (rows.isEmpty() || !rows.first().isObject()) {
            return std::nullopt;
        }
        profile = rows.first().toObject();
    } else if (dataValue.isObject()) {
        profile = dataValue.toObject();
    }

    const QJsonValue idValue = profile.value(QStringLiteral("user_id"));
    qint64 userId = 0;
    if (idValue.isDouble()) {
        // WR-04: prove the value is a finite, integral, positive id strictly
        // below 2^63 BEFORE converting. A truncating cast would silently map
        // 111.5 or an out-of-range value onto a legal id.
        const double raw = idValue.toDouble();
        constexpr double kTwoTo63 = 9223372036854775808.0; // first id 64 bits cannot hold
        if (!std::isfinite(raw) || raw <= 0.0 || raw >= kTwoTo63
            || std::trunc(raw) != raw) {
            return std::nullopt;
        }
        userId = static_cast<qint64>(raw);
    } else if (idValue.isString()) {
        bool ok = false;
        userId = idValue.toString().toLongLong(&ok);
        if (!ok) {
            return std::nullopt;
        }
    }
    const QString name = profile.value(QStringLiteral("name")).toString();
    // WR-04: exact requested-id equality is the whole contract. A mismatched
    // row would put one person's identity on another sender's card while the
    // card's moderation actions still target the requested sender.
    if (userId <= 0 || name.isEmpty() || userId != requestedUserId) {
        return std::nullopt;
    }
    UserProfile user;
    user.userId = userId;
    user.name = name;
    user.avatarUrl = profile.value(QStringLiteral("profile_picture")).toString();
    return user;
}

ChannelMe KickWrite::parseChannelMeBody(const QByteArray &body)
{
    // The ONLY /me document this phase captured is the 401
    // {"message":"Unauthenticated."} — it has NO role field. Inventing a
    // field name to "recognize" would be the guess T-04-23 forbids, so any
    // document without a KNOWN role field stays unrecognized and the gate
    // fails OPEN (the server's 403 remains the authority). One warning, once.
    const QJsonDocument document = QJsonDocument::fromJson(body);
    Q_UNUSED(document);
    static bool warned = false;
    if (!warned) {
        warned = true;
        qWarning() << "kick: channel-role document has no recognized role field"
                      " - moderation gate stays fail-open (server 403 is authority)";
    }
    return ChannelMe{}; // recognized=false, isModerator=false
}

bool KickWrite::followSourceProven()
{
    // 04-16 replaced the 04-04 record ({"source":"none"} after the /followers
    // 404) with a live capture of GET /api/v2/channels/{slug}/users/{username}:
    // status 200, top-level following_since present, 2023-04-07T01:22:51Z for
    // a follower. The route and field are proven, so the card may ask.
    return true;
}

QString KickWrite::followSinceField()
{
    return QStringLiteral("following_since");
}

FollowState KickWrite::parseChannelUserBody(const QByteArray &body)
{
    // This document is FLAT (no `data` wrapper). parseFollowStateBody already
    // tolerates both shapes and reads only the named field; an empty string
    // (non-follower) is a present-but-invalid date and stays unavailable.
    return parseFollowStateBody(body, followSinceField());
}

FollowState KickWrite::parseFollowStateBody(const QByteArray &body, const QString &sinceField)
{
    // Pure parser for a PROVEN field name. Empty sinceField means the capture
    // proved none — unavailable, never a guessed date. A partial body (a date
    // under some other key) yields unavailable: only the proven field counts.
    FollowState state;
    if (sinceField.isEmpty()) {
        return state;
    }
    const QJsonDocument document = QJsonDocument::fromJson(body);
    if (!document.isObject()) {
        return state;
    }
    QJsonObject root = document.object();
    const QJsonValue dataValue = root.value(QStringLiteral("data"));
    if (dataValue.isObject()) {
        root = dataValue.toObject();
    }
    const QJsonValue sinceValue = root.value(sinceField);
    if (!sinceValue.isString()) {
        return state;
    }
    const QString raw = sinceValue.toString();
    QDateTime parsed = QDateTime::fromString(raw, Qt::ISODate);
    if (!parsed.isValid()) {
        return state;
    }
    state.available = true;
    state.sinceIsUtc = (parsed.timeSpec() == Qt::UTC || raw.endsWith(QLatin1Char('Z')));
    state.since = parsed;
    return state;
}

// ── 04-04: moderation builders ───────────────────────────────────────────

QByteArray KickWrite::buildBanBody(qint64 broadcasterUserId, qint64 userId,
                                   int durationMinutes, const QString &reason)
{
    QJsonObject body;
    body.insert(QStringLiteral("broadcaster_user_id"),
                static_cast<double>(broadcasterUserId));
    body.insert(QStringLiteral("user_id"), static_cast<double>(userId));
    if (!reason.isEmpty()) {
        body.insert(QStringLiteral("reason"), reason);
    }
    // `duration` present ONLY for a timed ban; omitted means permanent.
    if (durationMinutes > 0) {
        body.insert(QStringLiteral("duration"), durationMinutes);
    }
    return QJsonDocument(body).toJson(QJsonDocument::Compact);
}

QByteArray KickWrite::buildUnbanBody(qint64 broadcasterUserId, qint64 userId)
{
    QJsonObject body;
    body.insert(QStringLiteral("broadcaster_user_id"),
                static_cast<double>(broadcasterUserId));
    body.insert(QStringLiteral("user_id"), static_cast<double>(userId));
    return QJsonDocument(body).toJson(QJsonDocument::Compact);
}

QByteArray KickWrite::buildDeleteBody()
{
    // The delete route takes its target in the path and carries NO body.
    return {};
}

QUrl KickWrite::buildDeleteMessageUrl(const QString &uuid)
{
    return deleteMessageUrl(uuid);
}

// ── I/O ──────────────────────────────────────────────────────────────────

void KickWrite::sendMessage(const QString &content, UserId broadcasterUserId,
                            const QString &replyToId, WriteCallback done)
{
    Q_ASSERT(QThread::currentThread() == thread());

    const QByteArray body = buildSendBody(content, broadcasterUserId, replyToId);
    QNetworkReply *reply = makeRequest(sendUrl(), "POST",
                                       QByteArrayLiteral("application/json"), body,
                                       kWriteTimeoutMs);
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, done = std::move(done)]() mutable {
        const int status = reply->attribute(
            QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray responseBody = readBoundedBody(reply, kMaxResponseBytes);
        const QNetworkReply::NetworkError networkError = reply->error();
        const int retryAfter = retryAfterSecondsOf(reply);
        // The reply joined activeReplies_ in makeRequest; retire it on every
        // exit path so a long session's sends do not accumulate finished
        // replies (and their parented sockets) until close().
        retireReply(reply);

        if ((status == 200 || status == 204) && networkError == QNetworkReply::NoError) {
            if (auto receipt = parseSendResponse(responseBody)) {
                done(WriteResult(std::move(*receipt)));
                return;
            }
            // A 200 whose payload is not a sent acknowledgement (is_sent:false
            // or no message_id) is a rejection the server dressed as success.
            done(WriteResult{std::unexpected(WriteError{
                WriteFailure::InvalidRequest, status,
                QStringLiteral("send answer did not acknowledge the message"),
                excerptOf(responseBody), 0})});
            return;
        }
        const auto failure = classifyWriteFailure(status, responseBody, networkError,
                                                  retryAfter);
        done(WriteResult{std::unexpected(failure.value_or(WriteError{
            WriteFailure::Network, status, QStringLiteral("unclassified send failure"),
            excerptOf(responseBody), 0}))});
    });
}

void KickWrite::fetchUser(qint64 userId, ProfileCallback done)
{
    Q_ASSERT(QThread::currentThread() == thread());

    if (userId <= 0) {
        done(std::nullopt, WriteError{WriteFailure::InvalidRequest, 0,
                                      QStringLiteral("non-positive user id"), {}, 0});
        return;
    }
    QNetworkReply *reply = makeRequest(usersByIdUrl(userId), "GET", {}, {},
                                       kWriteTimeoutMs);
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, userId, done = std::move(done)]() mutable {
        const int status = reply->attribute(
            QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray responseBody = readBoundedBody(reply, kMaxResponseBytes);
        const QNetworkReply::NetworkError networkError = reply->error();
        const int retryAfter = retryAfterSecondsOf(reply);
        retireReply(reply);

        if ((status == 200) && networkError == QNetworkReply::NoError) {
            if (auto profile = parseUserByIdBody(responseBody, userId)) {
                done(std::move(profile), std::nullopt);
                return;
            }
            done(std::nullopt, WriteError{WriteFailure::InvalidRequest, status,
                                          QStringLiteral("user document did not "
                                                         "match the requested id"),
                                          {}, 0});
            return;
        }
        done(std::nullopt, classifyWriteFailure(status, responseBody, networkError,
                                                retryAfter));
    });
}

void KickWrite::fetchChannelFollowState(const QString &slug, const QString &username,
                                        FollowStateCallback done)
{
    Q_ASSERT(QThread::currentThread() == thread());

    if (slug.isEmpty() || username.isEmpty()) {
        done(FollowState{}, WriteError{WriteFailure::InvalidRequest, 0,
                                       QStringLiteral("follow route needs a channel slug and a "
                                                      "username"),
                                       {}, 0});
        return;
    }
    QNetworkReply *reply = makeRequest(channelUserUrl(slug, username), "GET", {}, {},
                                       kWriteTimeoutMs);
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, done = std::move(done)]() mutable {
        const int status = reply->attribute(
            QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray responseBody = readBoundedBody(reply, kMaxResponseBytes);
        const QNetworkReply::NetworkError networkError = reply->error();
        const int retryAfter = retryAfterSecondsOf(reply);
        retireReply(reply);

        if ((status == 200) && networkError == QNetworkReply::NoError) {
            // 200 with an empty/unreadable field is "answered, no date": an
            // unavailable FollowState, not a transport error and never a guess.
            done(parseChannelUserBody(responseBody), std::nullopt);
            return;
        }
        done(FollowState{}, classifyWriteFailure(status, responseBody, networkError,
                                                 retryAfter));
    });
}

void KickWrite::requestChannelMe(const QString &slug, ChannelMeCallback done)
{
    Q_ASSERT(QThread::currentThread() == thread());

    QNetworkReply *reply = makeRequest(channelMeUrl(slug), "GET", {}, {},
                                       kWriteTimeoutMs);
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, done = std::move(done)]() mutable {
        const int status = reply->attribute(
            QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray responseBody = readBoundedBody(reply, kMaxResponseBytes);
        const QNetworkReply::NetworkError networkError = reply->error();
        const int retryAfter = retryAfterSecondsOf(reply);
        retireReply(reply);

        ChannelMe me;
        if (status == 200 && networkError == QNetworkReply::NoError) {
            me = parseChannelMeBody(responseBody);
        }
        // Any non-success (401/403/404/transport) intentionally leaves the
        // role UNRECOGNIZED: the gate fails open and the server's 403 on the
        // verb itself is the authority (T-04-23). No client-side denial.
        Q_UNUSED(retryAfter);
        done(me);
    });
}

void KickWrite::runVoid(const QUrl &url, const QByteArray &verb, const QByteArray &body,
                        VoidCallback done)
{
    Q_ASSERT(QThread::currentThread() == thread());

    QNetworkReply *reply = makeRequest(url, verb, QByteArrayLiteral("application/json"),
                                       body, kWriteTimeoutMs);
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, done = std::move(done)]() mutable {
        const int status = reply->attribute(
            QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray responseBody = readBoundedBody(reply, kMaxResponseBytes);
        const QNetworkReply::NetworkError networkError = reply->error();
        const int retryAfter = retryAfterSecondsOf(reply);
        retireReply(reply);

        // 200 and 204 are both success for the moderation family.
        if ((status == 200 || status == 204) && networkError == QNetworkReply::NoError) {
            done(VoidResult(Unit{}));
            return;
        }
        const auto failure = classifyWriteFailure(status, responseBody, networkError,
                                                  retryAfter);
        done(VoidResult{std::unexpected(failure.value_or(WriteError{
            WriteFailure::Network, status,
            QStringLiteral("unclassified moderation failure"),
            excerptOf(responseBody), 0}))});
    });
}

void KickWrite::deleteMessage(const QString &uuid, VoidCallback done)
{
    // Target in the path, NO body (buildDeleteBody) — never a delete helper
    // that cannot carry one, so the unban path below has a single discipline.
    runVoid(deleteMessageUrl(uuid), "DELETE", buildDeleteBody(), std::move(done));
}

void KickWrite::banUser(qint64 broadcasterUserId, qint64 userId, int durationMinutes,
                        const QString &reason, VoidCallback done)
{
    runVoid(bansUrl(), "POST", buildBanBody(broadcasterUserId, userId, durationMinutes, reason),
            std::move(done));
}

void KickWrite::unbanUser(qint64 broadcasterUserId, qint64 userId, VoidCallback done)
{
    // DELETE /moderation/bans REQUIRES its JSON body — hence
    // sendCustomRequest inside makeRequest, never a body-less delete.
    runVoid(bansUrl(), "DELETE", buildUnbanBody(broadcasterUserId, userId), std::move(done));
}

void KickWrite::capture(const QUrl &url, const QByteArray &verb, const QByteArray &body,
                        CaptureCallback done)
{
    Q_ASSERT(QThread::currentThread() == thread());

    QNetworkReply *reply = makeRequest(url, verb,
                                       QByteArrayLiteral("application/json"), body,
                                       kCaptureTimeoutMs);
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, done = std::move(done)]() mutable {
        CaptureResponse response;
        response.status = reply->attribute(
            QNetworkRequest::HttpStatusCodeAttribute).toInt();
        response.body = readBoundedBody(reply, kMaxResponseBytes);
        const QNetworkReply::NetworkError networkError = reply->error();
        const QString errorString = reply->errorString();
        // Retire before dispatching: makeRequest filed this reply under
        // activeReplies_; capture runs on every moderation/diagnostic request,
        // so leaving it there leaks one finished reply per call.
        retireReply(reply);
        if (networkError != QNetworkReply::NoError && response.status == 0) {
            response.networkError = errorString;
        }
        done(std::move(response));
    });
}

void KickWrite::captureSelfProfile(CaptureCallback done)
{
    capture(usersUrl(), "GET", {}, std::move(done));
}

void KickWrite::captureSend(const QString &content, UserId broadcasterUserId,
                            CaptureCallback done)
{
    capture(sendUrl(), "POST", buildSendBody(content, broadcasterUserId), std::move(done));
}

void KickWrite::captureMe(const QString &slug, CaptureCallback done)
{
    capture(channelMeUrl(slug), "GET", {}, std::move(done));
}

void KickWrite::captureIntrospect(CaptureCallback done)
{
    capture(introspectUrl(), "POST", {}, std::move(done));
}

void KickWrite::captureUserById(qint64 userId, CaptureCallback done)
{
    capture(usersByIdUrl(userId), "GET", {}, std::move(done));
}

void KickWrite::captureFollowCandidate(const QString &slug, qint64 userId,
                                       CaptureCallback done)
{
    capture(channelFollowerUrl(slug, userId), "GET", {}, std::move(done));
}

void KickWrite::captureChannelUser(const QString &slug, const QString &username,
                                   CaptureCallback done)
{
    // 04-16: the proven follow route, captured raw so --freeze-write can name
    // the field and keep a real follower document as a fixture.
    capture(channelUserUrl(slug, username), "GET", {}, std::move(done));
}

void KickWrite::captureBan(qint64 broadcasterUserId, qint64 userId, int durationMinutes,
                           const QString &reason, CaptureCallback done)
{
    // The SHIPPING body (buildBanBody), so the status this records is the
    // server's verdict on what banUser would actually send — not a probe-only
    // shape. Used by --live-ban-probe to tell a permission verdict from a
    // client-side dead end.
    capture(bansUrl(), "POST",
            buildBanBody(broadcasterUserId, userId, durationMinutes, reason),
            std::move(done));
}

} // namespace whisper::kick
