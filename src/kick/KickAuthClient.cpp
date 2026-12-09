#include "kick/KickAuthClient.h"

#include "util/ResponseSize.h"

#include <QCoreApplication>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QThread>
#include <QUrlQuery>

namespace whisper::kick {

namespace {

// One explicit per-request bound, matching KickRest's discipline.
constexpr qint64 kRequestTimeoutMs = 15'000;
// Token/introspection/profile bodies are tiny; a bigger one is hostile.
constexpr qint64 kMaxResponseBytes = 8 * 1024 * 1024;

// D-12: the honest User-Agent on every call. Never a browser impersonation.
QByteArray userAgent()
{
    return "Whisper/" + QCoreApplication::applicationVersion().toUtf8();
}

// Never log or surface the body of an identity response: it can carry a
// token. Only the status code is ever inspected here.

} // namespace

KickAuthClient::KickAuthClient(QObject *parent)
    : QObject(parent)
    , network_(new QNetworkAccessManager(this))
{
}

KickAuthClient::~KickAuthClient()
{
    close();
}

QNetworkReply *KickAuthClient::makeRequest(const QUrl &url, const QByteArray &verb,
                                           const QByteArray &contentType,
                                           const QByteArray &body,
                                           const QByteArray &bearerToken)
{
    Q_ASSERT(QThread::currentThread() == thread()); // GUI-thread-only

    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::UserAgentHeader, userAgent());
    request.setTransferTimeout(kRequestTimeoutMs);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::NoLessSafeRedirectPolicy);
    if (!bearerToken.isEmpty()) {
        request.setRawHeader("Authorization", "Bearer " + bearerToken);
    }

    QNetworkReply *reply = nullptr;
    if (verb == "GET") {
        reply = network_->get(request);
    } else {
        request.setHeader(QNetworkRequest::ContentTypeHeader, contentType);
        reply = network_->sendCustomRequest(request, verb, body);
    }
    activeReplies_.insert(reply);
    guardResponseSize(reply, kMaxResponseBytes);
    return reply;
}

void KickAuthClient::retireReply(QNetworkReply *reply)
{
    activeReplies_.remove(reply);
    reply->deleteLater();
}

void KickAuthClient::close()
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (activeReplies_.isEmpty()) {
        return; // idempotent no-op
    }
    const QSet<QNetworkReply *> inFlight = activeReplies_;
    activeReplies_.clear();
    for (QNetworkReply *reply : inFlight) {
        // Drop every completion bound to this object FIRST, then abort: no
        // callback can outlive close().
        reply->disconnect(this);
        reply->abort();
        delete reply;
    }
}

void KickAuthClient::exchangeCode(const QByteArray &formBody, TokenCallback done)
{
    exchangeCodeAt(KickAuth::tokenEndpoint(),
                   QByteArrayLiteral("application/x-www-form-urlencoded"), formBody,
                   std::move(done));
}

void KickAuthClient::refreshToken(const QByteArray &formBody, TokenCallback done)
{
    refreshTokenAt(KickAuth::tokenEndpoint(),
                   QByteArrayLiteral("application/x-www-form-urlencoded"), formBody,
                   std::move(done));
}

void KickAuthClient::exchangeCodeAt(const QUrl &url, const QByteArray &contentType,
                                    const QByteArray &body, TokenCallback done)
{
    QNetworkReply *reply = makeRequest(url, "POST", contentType, body, {});
    connect(reply, &QNetworkReply::finished, this, [this, reply, done = std::move(done)]() mutable {
        retireReply(reply);
        const int status =
            reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status == 200) {
            done(KickAuth::parseTokenResponse(readBoundedBody(reply, kMaxResponseBytes)));
            return;
        }
        done(std::nullopt);
    });
}

void KickAuthClient::refreshTokenAt(const QUrl &url, const QByteArray &contentType,
                                    const QByteArray &body, TokenCallback done)
{
    QNetworkReply *reply = makeRequest(url, "POST", contentType, body, {});
    connect(reply, &QNetworkReply::finished, this, [this, reply, done = std::move(done)]() mutable {
        retireReply(reply);
        const int status =
            reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status == 200) {
            done(KickAuth::parseTokenResponse(readBoundedBody(reply, kMaxResponseBytes)));
            return;
        }
        done(std::nullopt);
    });
}

void KickAuthClient::introspect(const QString &accessToken, IntrospectCallback done)
{
    QNetworkReply *reply = makeRequest(KickAuth::introspectEndpoint(), "POST",
                                       QByteArrayLiteral("application/x-www-form-urlencoded"),
                                       {}, accessToken.toUtf8());
    connect(reply, &QNetworkReply::finished, this, [this, reply, done = std::move(done)]() mutable {
        retireReply(reply);
        const int status =
            reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status == 200) {
            done(KickAuth::parseIntrospectResponse(readBoundedBody(reply, kMaxResponseBytes)));
            return;
        }
        done(std::nullopt);
    });
}

void KickAuthClient::fetchSelfProfile(const QString &accessToken, ProfileCallback done)
{
    QNetworkReply *reply =
        makeRequest(KickAuth::usersEndpoint(), "GET", {}, {}, accessToken.toUtf8());
    connect(reply, &QNetworkReply::finished, this, [this, reply, done = std::move(done)]() mutable {
        retireReply(reply);
        const int status =
            reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status == 200) {
            done(KickAuth::parseUserProfileBody(readBoundedBody(reply, kMaxResponseBytes)));
            return;
        }
        done(std::nullopt);
    });
}

void KickAuthClient::revoke(const QString &token, const QString &tokenHintType)
{
    if (token.isEmpty()) {
        return;
    }
    // RFC 7009: both parameters belong in the request entity. The endpoint URL
    // stays query-free so no credential reaches routine URL metadata.
    QUrlQuery form;
    form.addQueryItem(QStringLiteral("token"), token);
    form.addQueryItem(QStringLiteral("token_hint_type"), tokenHintType);
    const QByteArray body = form.toString(QUrl::FullyEncoded).toUtf8();

    QNetworkReply *reply = makeRequest(KickAuth::revokeEndpoint(), "POST",
                                       QByteArrayLiteral("application/x-www-form-urlencoded"),
                                       body, {});
    // Fire-and-forget: the result never changes local state, and the token is
    // already being discarded. The reply still retires cleanly.
    connect(reply, &QNetworkReply::finished, this, [this, reply]() { retireReply(reply); });
}

} // namespace whisper::kick
