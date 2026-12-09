#include "kick/KickRest.h"

#include "util/JsonNumbers.h"
#include "util/ResponseSize.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSslError>
#include <QThread>
#include <QUrl>

#include <algorithm>
#include <cmath>
#include <memory>

namespace whisper::kick {

namespace {

// Helix's timeout discipline (Helix.cpp:434): one explicit per-request bound.
constexpr qint64 kRequestTimeoutMs = 10'000;

// The history page's OWN short bound (RESEARCH Open Question 1: 2-4 s):
// backfill is an enhancement, never a gate (D2-12) â€” a slow page must
// lose to the live-only degradation, not hold the join (T-02-13).
constexpr qint64 kHistoryTimeoutMs = 4'000;

// D-12: the honest User-Agent on EVERY call â€” a block against it is
// recorded evidence, never a problem to engineer around. Never a browser
// impersonation string, never TLS-fingerprint tricks.
QByteArray userAgent()
{
    return "Whisper/" + QCoreApplication::applicationVersion().toUtf8();
}

// â”€â”€ Endpoint strings â€” the ONLY home of kick.com URLs (isolation rule) â”€â”€
QUrl channelLookupUrl(const QString &slug)
{
    // Encode the segment so a pasted slug ("a/b?c") can never rewrite the
    // route; ordinary Kick slugs encode to themselves.
    return QUrl(QStringLiteral("https://kick.com/api/v2/channels/")
                + QString::fromLatin1(QUrl::toPercentEncoding(slug)));
}

QUrl descriptorUrl(qint64 channel)
{
    return QUrl(QStringLiteral("https://web.kick.com/api/v1/realtime/channels/%1/chat/connection")
                    .arg(channel));
}

// The channelless variant â€” the manual chatroom-ID rung's negotiation
// endpoint (serves every chat per the RESEARCH connection map).
QUrl generalDescriptorUrl()
{
    return QUrl(QStringLiteral("https://web.kick.com/api/v1/realtime/connection"));
}

QUrl guestAuthUrl()
{
    return QUrl(QStringLiteral("https://web.kick.com/api/v1/realtime/auth/connection"));
}

// The one-page history endpoint (02-03): NUMERIC channel id only â€” the
// slug form of this path returns the HTML SPA page, never JSON (RESEARCH
// Verified Wire Contract Â§5), so fetchHistory's guard never lets a slug
// or a non-positive id reach here.
QUrl historyUrl(qint64 channel)
{
    return QUrl(QStringLiteral("https://kick.com/api/v2/channels/%1/messages")
                    .arg(channel));
}

// 05-10 (D5-26): the probe reuses the existing channel endpoint. ANY received
// HTTP status proves the candidate tunnel carried an end-to-end response â€” a
// 404 for a channel-less slug included â€” so no separate probe endpoint is
// invented here.
QUrl proxyProbeUrl()
{
    return channelLookupUrl(QStringLiteral("kick"));
}

// The probe's own bound: one slow candidate must lose to a truthful Timeout,
// never hang the Test connection surface (T-05-30).
constexpr qint64 kProbeTimeoutMs = 10'000;

// Lenient id reading â€” numbers on the wire, but never trust field types
// ("Trusting field types/encoding" is the documented anti-pattern).
std::optional<qint64> readId(const QJsonObject &object, const QString &key)
{
    return jsonInteger(object.value(key));
}

// Both documented id spellings, leniently: flat keys, or the nested objects
// the kicksdk recordings show (user.id / chatroom.id / top-level id).
std::optional<qint64> chatroomIdFrom(const QJsonObject &root)
{
    if (const auto flat = readId(root, QStringLiteral("chatroom_id"))) {
        return flat;
    }
    return readId(root.value(QStringLiteral("chatroom")).toObject(), QStringLiteral("id"));
}

std::optional<qint64> channelIdFrom(const QJsonObject &root)
{
    if (const auto flat = readId(root, QStringLiteral("channel_id"))) {
        return flat;
    }
    return readId(root, QStringLiteral("id"));
}

std::optional<qint64> userIdFrom(const QJsonObject &root)
{
    if (const auto flat = readId(root, QStringLiteral("user_id"))) {
        return flat;
    }
    return readId(root.value(QStringLiteral("user")).toObject(), QStringLiteral("id"));
}

// Cloudflare challenge detection â€” the body-based half of "blocked", so a
// challenge served under any status code still maps correctly. Detection is
// internal-only; the body is never logged whole.
bool looksLikeCloudflareChallenge(const QByteArray &body)
{
    if (body.isEmpty()) {
        return false;
    }
    const QByteArray lowered = body.toLower();
    return lowered.contains("cdn-cgi/challenge-platform")
        || lowered.contains("cf-chl")        // cf-challenge / _cf_chl_opt
        || lowered.contains("just a moment");
}

QByteArray excerptOf(const QByteArray &body)
{
    return body.left(200);
}

// No Kick REST answer is legitimately this large; a bigger body means a
// hostile or broken endpoint and is dropped before it is parsed.
constexpr qint64 kMaxResponseBytes = 8 * 1024 * 1024;

// 05-02 (D5-05): lenient viewer-count reading. The wire occasionally sends
// numbers as strings (RESEARCH: followers_count/viewer_count both do), so both
// forms are accepted. A negative, fractional, non-finite or out-of-range value
// is UNKNOWN â€” never zero: absent information must not render as "0 viewers",
// and JSON doubles are only exact up to 2^53.
std::optional<qint64> readViewerCount(const QJsonValue &value)
{
    constexpr double kMaxExactJsonInteger = 9007199254740992.0; // 2^53
    if (value.isDouble()) {
        const double number = value.toDouble();
        if (!std::isfinite(number) || number < 0.0
            || number > kMaxExactJsonInteger || std::floor(number) != number) {
            return std::nullopt;
        }
        return static_cast<qint64>(number);
    }
    if (value.isString()) {
        bool ok = false;
        const qint64 parsed = value.toString().toLongLong(&ok);
        if (ok && parsed >= 0) {
            return parsed;
        }
    }
    return std::nullopt;
}

// The livestream flag arrives as a JSON bool in every recorded body; numbers
// and strings are accepted leniently (never trust field types).
bool readLiveFlag(const QJsonValue &value)
{
    if (value.isBool()) {
        return value.toBool();
    }
    if (value.isDouble()) {
        return value.toDouble() != 0.0;
    }
    if (value.isString()) {
        const QString text = value.toString().trimmed().toLower();
        return text == QStringLiteral("true") || text == QStringLiteral("1");
    }
    return false;
}

// `subscriber_badges` is a channel-authored ladder keyed by month count
// (1/2/3/6/9/12/18/24/30 in the live capture). Ascending, positive months,
// allowlisted art only.
QVector<SubscriberBadgeTier> subscriberBadgesFrom(const QJsonObject &root)
{
    QVector<SubscriberBadgeTier> tiers;
    const QJsonArray array = root.value(QStringLiteral("subscriber_badges")).toArray();
    for (const QJsonValue &value : array) {
        if (!value.isObject()) {
            continue;
        }
        const QJsonObject entry = value.toObject();
        const auto months = readId(entry, QStringLiteral("months"));
        if (!months || *months <= 0) {
            continue;
        }
        const QString image = allowedSubscriberBadgeUrl(
            entry.value(QStringLiteral("badge_image")).toObject()
                .value(QStringLiteral("src")).toString());
        if (image.isEmpty()) {
            continue;
        }
        tiers.append(SubscriberBadgeTier{*months, image});
    }
    std::stable_sort(tiers.begin(), tiers.end(),
                     [](const SubscriberBadgeTier &a, const SubscriberBadgeTier &b) {
                         return a.months < b.months;
                     });
    return tiers;
}

// The Qt error NAME â€” never a payload â€” so the spike's recorded lines can say
// WHICH transport failure occurred (bot-challenge vs network failure is the
// distinction the blocked/connect vocabulary split exists for).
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
    case QNetworkReply::ContentAccessDenied:
        return QStringLiteral("ContentAccessDenied");
    case QNetworkReply::ContentOperationNotPermittedError:
        return QStringLiteral("ContentOperationNotPermitted");
    case QNetworkReply::AuthenticationRequiredError:
        return QStringLiteral("AuthenticationRequired");
    case QNetworkReply::UnknownContentError:
        return QStringLiteral("UnknownContent");
    case QNetworkReply::UnknownNetworkError:
        return QStringLiteral("UnknownNetwork");
    default:
        return QStringLiteral("QtError%1").arg(static_cast<int>(error));
    }
}

} // namespace

KickRest::KickRest(QObject *parent)
    : QObject(parent)
    , network_(new QNetworkAccessManager(this))
{
}

KickRest::~KickRest()
{
    close();
}

QNetworkReply *KickRest::makeRequest(const QUrl &url, const QByteArray &verb,
                                     const QByteArray &contentType,
                                     const QByteArray &body, qint64 timeoutMs)
{
    Q_ASSERT(QThread::currentThread() == thread()); // GUI-thread-only

    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::UserAgentHeader, userAgent());
    request.setTransferTimeout(timeoutMs);
    // The endpoints are stable HTTPS paths; redirects are followed only
    // within the same-scheme/same-host safety Qt defines.
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::NoLessSafeRedirectPolicy);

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

void KickRest::retireReply(QNetworkReply *reply)
{
    activeReplies_.remove(reply);
    reply->deleteLater();
}

void KickRest::close()
{
    Q_ASSERT(QThread::currentThread() == thread());

    const QSet<QNetworkReply *> inFlight = activeReplies_;
    activeReplies_.clear();
    for (QNetworkReply *reply : inFlight) {
        // Drop every completion bound to this object FIRST, then abort: the
        // in-flight callback never fires after close() (the Pitfall-6
        // shutdown race dies here), and the reply dies now, not later.
        reply->disconnect(this);
        reply->abort();
        delete reply;
    }

    const QSet<QNetworkReply *> probes = probeReplies_;
    probeReplies_.clear();
    for (QNetworkReply *reply : probes) {
        // A probe aborted by close() does NOT complete. The manager is the
        // reply's parent (one manager per probe), so deleting it destroys the
        // reply â€” its completion is already disconnected.
        QNetworkAccessManager *probeNetwork = reply->manager();
        reply->disconnect(this);
        reply->abort();
        delete probeNetwork;
    }
}

ProxyProbeOutcome KickRest::classifyProxyReply(const QNetworkReply &reply)
{
    // The received-status half is authoritative BEFORE any error enum: Qt
    // reports 403 as ContentAccessDenied and 500 as InternalServerError, yet
    // both prove the tunnel carried an HTTP response end to end. Status 0 is
    // the only "nothing came back" signal, and only that class may fail.
    const int status =
        reply.attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status > 0) {
        return ProxyProbeOutcome{ProxyProbeReason::Reachable, status};
    }

    // Fixed failure classes â€” never collapsed into one generic error, and
    // never carrying the proxy credential or a response byte.
    switch (reply.error()) {
    case QNetworkReply::ProxyConnectionRefusedError:
        return ProxyProbeOutcome{ProxyProbeReason::Refused, 0};
    case QNetworkReply::TimeoutError:
    case QNetworkReply::ProxyTimeoutError:
        // Both timeout spellings are the SAME user-visible class: the bound
        // elapsed before any status arrived (direct transfer timeout vs the
        // SOCKS negotiation timeout).
        return ProxyProbeOutcome{ProxyProbeReason::Timeout, 0};
    case QNetworkReply::ProxyAuthenticationRequiredError:
        return ProxyProbeOutcome{ProxyProbeReason::AuthFailure, 0};
    case QNetworkReply::HostNotFoundError:
    case QNetworkReply::ProxyNotFoundError:
        // The proxy host (or the tunneled name) could not be resolved.
        return ProxyProbeOutcome{ProxyProbeReason::HostNotFound, 0};
    default:
        return ProxyProbeOutcome{ProxyProbeReason::NetworkError, 0};
    }
}

void KickRest::probeProxy(const QNetworkProxy &candidate, ProxyProbeCallback done)
{
    Q_ASSERT(QThread::currentThread() == thread()); // GUI-thread-only

    // ONE dedicated manager per invocation. It cannot inherit the live
    // manager's route (the probe must never disturb live traffic) and two
    // overlapping candidates can never share a proxy setting. Nothing here
    // touches the global application-proxy setter.
    auto *probeNetwork = new QNetworkAccessManager(this);
    probeNetwork->setProxy(candidate);

    QNetworkRequest request(proxyProbeUrl());
    request.setHeader(QNetworkRequest::UserAgentHeader, userAgent());
    request.setTransferTimeout(kProbeTimeoutMs);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::NoLessSafeRedirectPolicy);

    QNetworkReply *reply = probeNetwork->get(request);
    probeReplies_.insert(reply);

    // Exactly-one-completion guard: whatever the timeout/error/redirect race,
    // the callback runs once and never after the reply was retired.
    auto completed = std::make_shared<bool>(false);
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, probeNetwork, done = std::move(done), completed]() mutable {
        if (*completed) {
            return;
        }
        *completed = true;
        const ProxyProbeOutcome outcome = classifyProxyReply(*reply);
        probeReplies_.remove(reply);
        // The reply first, then its manager; both deferred so the signal
        // emission itself is never deleting its own sender.
        reply->deleteLater();
        probeNetwork->deleteLater();
        if (done) {
            done(outcome);
        }
    });
}

void KickRest::resolveChannel(const QString &slug, LookupCallback done)
{
    if (slug.isEmpty()) {
        // Defensive: an empty slug is a missing channel, never a network
        // call with a garbage URL.
        done(LookupResult{std::unexpected(
            LookupError{FailureReason::NotFound, 0, QStringLiteral("empty slug"), {}})});
        return;
    }

    QNetworkReply *reply = makeRequest(channelLookupUrl(slug), "GET", {}, {},
                                       kRequestTimeoutMs);
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, done = std::move(done)]() mutable {
        retireReply(reply);

        const int status = reply->attribute(
            QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray body = readBoundedBody(reply, kMaxResponseBytes);
        const QNetworkReply::NetworkError networkError = reply->error();

        if (networkError == QNetworkReply::NoError || status > 0) {
            if (auto ids = parseChannelBody(body); ids && status == 200) {
                // 05-02 (D5-05): the SAME response carries the open-time
                // status snapshot. A separate parse â€” an offline channel's
                // "livestream": null is legitimate status, never a reason to
                // fail the lookup. No second request is issued.
                ids->status = parseStatusBody(body);
                done(LookupResult(std::move(*ids)));
                return;
            }
        }
        LookupError failure = classifyLookupFailure(status, body, networkError);
        if (status == 0) {
            // Transport-level: append Qt's own error string â€” the honest raw
            // detail (e.g. "Connection closed", "TLS initialization failed")
            // that separates a Kill-edge refusal from a local stack problem.
            // The public lookup carries no token, so nothing sensitive can
            // ride along (V3/V7).
            failure.detail = failure.detail + QStringLiteral(" [")
                              + reply->errorString() + QStringLiteral("]");
        }
        done(LookupResult{std::unexpected(failure)});
    });
}

void KickRest::requestDescriptor(ChannelId channel, const QUuid &clientUuid,
                                 DescriptorCallback done)
{
    sendDescriptorRequest(descriptorUrl(channel.value), clientUuid, std::move(done));
}

void KickRest::requestGeneralDescriptor(const QUuid &clientUuid, DescriptorCallback done)
{
    sendDescriptorRequest(generalDescriptorUrl(), clientUuid, std::move(done));
}

void KickRest::sendDescriptorRequest(const QUrl &url, const QUuid &clientUuid,
                                     DescriptorCallback done)
{
    // Pattern 2: the POST body declares BOTH accepted providers â€” the
    // transport is never hardcoded (the 2026-10-13 Pusher revocation is the
    // proof hardcoded transports die same-day).
    const QJsonObject client{
        {QStringLiteral("id"), clientUuid.toString(QUuid::WithoutBraces)},
        {QStringLiteral("type"), QStringLiteral("web")},
    };
    const QJsonArray acceptedProviders{
        QJsonObject{{QStringLiteral("provider"), QStringLiteral("pusher")}},
        QJsonObject{{QStringLiteral("provider"), QStringLiteral("centrifugo")}},
    };
    const QJsonObject body{
        {QStringLiteral("client"), client},
        {QStringLiteral("capabilities"),
         QJsonObject{{QStringLiteral("accepted_providers"), acceptedProviders}}},
    };
    const QByteArray payload = QJsonDocument(body).toJson(QJsonDocument::Compact);

    QNetworkReply *reply = makeRequest(url, "POST",
                                        QByteArrayLiteral("application/json"), payload,
                                        kRequestTimeoutMs);
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, done = std::move(done)]() mutable {
        retireReply(reply);

        const int status = reply->attribute(
            QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray body = readBoundedBody(reply, kMaxResponseBytes);

        if (auto info = parseDescriptorBody(body); info && status == 200
            && reply->error() == QNetworkReply::NoError) {
            done(DescriptorResult(std::move(*info)));
            return;
        }
        if (status == 200) {
            done(DescriptorResult{std::unexpected(DescriptorError{
                FailureReason::Connect, status,
                QStringLiteral("descriptor answer unparseable")})});
            return;
        }
        // The statusâ†’reason mapping is classifyLookupFailure's one policy â€”
        // descriptor and auth failures reuse the same vocabulary mapping.
        const LookupError mapped = classifyLookupFailure(status, body, reply->error());
        done(DescriptorResult{std::unexpected(
            DescriptorError{mapped.reason, mapped.httpStatus, mapped.detail})});
    });
}

void KickRest::requestGuestJwt(const QUuid &clientUuid, AuthCallback done)
{
    const QJsonObject body{
        {QStringLiteral("client_id"), clientUuid.toString(QUuid::WithoutBraces)},
    };
    const QByteArray payload = QJsonDocument(body).toJson(QJsonDocument::Compact);

    QNetworkReply *reply = makeRequest(guestAuthUrl(), "POST",
                                       QByteArrayLiteral("application/json"), payload,
                                       kRequestTimeoutMs);
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, done = std::move(done)]() mutable {
        retireReply(reply);

        const int status = reply->attribute(
            QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray body = readBoundedBody(reply, kMaxResponseBytes);

        if (auto token = parseAuthBody(body); token && status == 200
            && reply->error() == QNetworkReply::NoError) {
            done(AuthResult(std::move(*token)));
            return;
        }
        if (status == 200) {
            done(AuthResult{std::unexpected(AuthError{
                FailureReason::Connect, status,
                QStringLiteral("auth answer unparseable")})});
            return;
        }
        const LookupError mapped = classifyLookupFailure(status, body, reply->error());
        done(AuthResult{std::unexpected(
            AuthError{mapped.reason, mapped.httpStatus, mapped.detail})});
    });
}

void KickRest::fetchHistory(ChannelId channel, HistoryCallback done)
{
    // The numeric-id guard (the WR-05 discipline, history edition): the
    // slug form of this endpoint returns the SPA's HTML page, so a
    // non-positive id is a caller bug or a degraded open â€” answer once,
    // synchronously, never touch the network.
    if (channel.value <= 0) {
        done(HistoryResult{std::unexpected(HistoryError{
            FailureReason::NotFound, 0,
            QStringLiteral("history requires a positive channel id")})});
        return;
    }

    QNetworkReply *reply = makeRequest(historyUrl(channel.value), "GET", {}, {},
                                       kHistoryTimeoutMs);
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, done = std::move(done)]() mutable {
        retireReply(reply);

        const int status = reply->attribute(
            QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray body = readBoundedBody(reply, kMaxResponseBytes);

        if (status == 200 && reply->error() == QNetworkReply::NoError) {
            if (auto page = parseHistoryBody(body)) {
                done(HistoryResult(std::move(*page)));
                return;
            }
            // A 200 that will not parse is the drift case â€” the same
            // mapping classifyLookupFailure gives the lookup's 200s.
            done(HistoryResult{std::unexpected(HistoryError{
                FailureReason::Connect, status,
                QStringLiteral("history answer unparseable")})});
            return;
        }
        // The statusâ†’reason mapping is classifyLookupFailure's one
        // policy â€” history failures reuse the D-09 vocabulary; the CALLER
        // maps every one of them to the same silent live-only degradation
        // (D2-12: no error panel, no retry ceremony).
        const LookupError mapped = classifyLookupFailure(status, body, reply->error());
        done(HistoryResult{std::unexpected(
            HistoryError{mapped.reason, mapped.httpStatus, mapped.detail})});
    });
}

std::optional<ChannelIds> KickRest::parseChannelBody(const QByteArray &body)
{
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        return std::nullopt;
    }

    const QJsonObject root = document.object();
    const auto chatroom = chatroomIdFrom(root);
    const auto channel = channelIdFrom(root);
    const auto user = userIdFrom(root);
    if (!chatroom || !channel || !user) {
        return std::nullopt; // the caller maps a missing id to NotFound
    }
    ChannelIds ids{UserId{*user}, ChannelId{*channel}, ChatroomId{*chatroom}};
    // 261208-sub-badges: the same response owns the real subscriber artwork.
    ids.subscriberBadges = subscriberBadgesFrom(root);
    return ids;
}

std::optional<ChannelStatus> KickRest::parseStatusBody(const QByteArray &body)
{
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        return std::nullopt; // malformed body â†’ no status (the ids decide)
    }

    const QJsonValue liveValue =
        document.object().value(QStringLiteral("livestream"));
    if (liveValue.isUndefined()) {
        // No field at all is drift, not proof of offline: unknown status.
        return std::nullopt;
    }
    if (liveValue.isNull()) {
        // The verified offline shape (thisisdara / trainwreckstv probes):
        // status is KNOWN and offline â€” never a parse failure.
        return ChannelStatus{/*known=*/true, /*live=*/false, /*viewerCount=*/-1,
                             /*viewerCountKnown=*/false, {}};
    }
    if (!liveValue.isObject()) {
        return std::nullopt; // present but unusable â†’ unknown, not offline
    }

    const QJsonObject live = liveValue.toObject();
    if (!readLiveFlag(live.value(QStringLiteral("is_live")))) {
        return ChannelStatus{true, false, -1, false, {}};
    }

    ChannelStatus status;
    status.known = true;
    status.live = true;
    if (const auto count = readViewerCount(live.value(QStringLiteral("viewer_count")))) {
        status.viewerCount = *count;
        status.viewerCountKnown = true;
    }
    status.streamTitle = live.value(QStringLiteral("session_title")).toString();
    return status;
}

std::optional<DescriptorInfo> KickRest::parseDescriptorBody(const QByteArray &body)
{
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        return std::nullopt;
    }

    const QJsonArray connections = document.object()
            .value(QStringLiteral("data")).toObject()
            .value(QStringLiteral("connections")).toArray();

    // Prefer the supported provider when both are offered; otherwise record
    // whatever Kick offered â€” a Pusher answer is unsupported-this-phase, not
    // a crash (Pattern 2: declare both, read back either).
    std::optional<DescriptorInfo> offered;
    for (const QJsonValue &connectionValue : connections) {
        const QJsonObject connection = connectionValue.toObject();
        const QString provider = connection.value(QStringLiteral("provider")).toString();
        const QJsonObject credentials = connection.value(QStringLiteral("credentials")).toObject();

        if (provider == QStringLiteral("centrifugo")) {
            const QUrl url(credentials.value(QStringLiteral("url")).toString());
            if (url.isValid() && !url.host().isEmpty()) {
                return DescriptorInfo{provider, url};
            }
        } else if (!offered.has_value() && !provider.isEmpty()) {
            // e.g. pusher credentials {app_key, cluster}: kept as the honest
            // record; the empty wssUrl can never pass validateWssUrl, so an
            // unsupported provider is structurally unable to open a socket.
            offered = DescriptorInfo{provider, QUrl()};
        }
    }
    return offered;
}

std::optional<QString> KickRest::parseAuthBody(const QByteArray &body)
{
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        return std::nullopt;
    }

    const QString token = document.object()
            .value(QStringLiteral("data")).toObject()
            .value(QStringLiteral("token")).toString();
    if (token.isEmpty()) {
        return std::nullopt;
    }
    // Opaque: returned byte-identical â€” never parsed, never logged, never
    // stored beyond the connection object's lifetime (V3/V7).
    return token;
}

LookupError KickRest::classifyLookupFailure(int httpStatus, const QByteArray &body,
                                            QNetworkReply::NetworkError networkError)
{
    // Checked in order so no generic path can mask a block (Pitfall 2):
    // 1. TLS-handshake refusal â€” the transport-level block signature.
    if (networkError == QNetworkReply::SslHandshakeFailedError) {
        return LookupError{FailureReason::Blocked, httpStatus,
                            QStringLiteral("TLS handshake refused by kick.com"), {}};
    }
    // 2. HTTP 403 â€” the classic Cloudflare bot verdict.
    if (httpStatus == 403) {
        return LookupError{FailureReason::Blocked, httpStatus,
                            QStringLiteral("HTTP 403 from kick.com"), excerptOf(body)};
    }
    // 3. Challenge body under any status (200-with-challenge happens).
    if (looksLikeCloudflareChallenge(body)) {
        return LookupError{FailureReason::Blocked, httpStatus,
                            QStringLiteral("Cloudflare challenge body"), excerptOf(body)};
    }
    // 4. Plain 404.
    if (httpStatus == 404) {
        return LookupError{FailureReason::NotFound, httpStatus,
                            QStringLiteral("HTTP 404 - channel not found"), excerptOf(body)};
    }
    // 5. A 200 that reached classify means the id fields were absent â€” the
    // documented drift case, a notfound rather than a connect.
    if (httpStatus == 200) {
        return LookupError{FailureReason::NotFound, httpStatus,
                            QStringLiteral("response lacked the id fields"), excerptOf(body)};
    }
    // 6. Everything else â€” timeouts, DNS, connection refused, 5xx â€” maps to
    // connect with the same diagnostic excerpt; the detail names the Qt
    // transport error so the spike lines carry the raw distinction.
    return LookupError{FailureReason::Connect, httpStatus,
                        QStringLiteral("network failure (") + networkErrorName(networkError)
                            + QStringLiteral(")"),
                        excerptOf(body)};
}

} // namespace whisper::kick
