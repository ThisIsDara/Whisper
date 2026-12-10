#pragma once

#include "kick/KickAuth.h"

#include <QByteArray>
#include <QNetworkAccessManager>
#include <QObject>
#include <QSet>
#include <QString>
#include <QUrl>

#include <functional>
#include <optional>

class QNetworkReply;

namespace whisper::kick {

// The HTTP seam for the OAuth endpoints, shaped like KickRest::makeRequest:
// ONE private request builder feeding typed wrappers, each completing exactly
// once with a std::optional carrying parse success or failure. Every reply is
// tracked so close() aborts without firing completions (the Pitfall-6 rule).
//
// T-04-05: the token, the Authorization header and every form body never
// reach a log line, an excerpt, or a UI string from this class.
class KickAuthClient : public QObject
{
    Q_OBJECT

public:
    using TokenCallback = std::function<void(std::optional<TokenResponse>)>;
    using IntrospectCallback = std::function<void(std::optional<IntrospectInfo>)>;
    using ProfileCallback = std::function<void(std::optional<UserProfile>)>;

    explicit KickAuthClient(QObject *parent = nullptr);
    ~KickAuthClient() override;

    KickAuthClient(const KickAuthClient &) = delete;
    KickAuthClient &operator=(const KickAuthClient &) = delete;

    void exchangeCode(const QByteArray &formBody, TokenCallback done);
    void refreshToken(const QByteArray &formBody, TokenCallback done);

    // Parameterised POSTs for proxy mode: same makeRequest seam, timeout,
    // response-size cap, reply tracking and 200 -> parseTokenResponse
    // settlement as the direct wrappers above. The caller supplies the
    // endpoint URL, content type and body so a JSON exchange/refresh through
    // the relay is byte-distinct from the direct form flow. Nothing here logs
    // a body or token.
    void exchangeCodeAt(const QUrl &url, const QByteArray &contentType,
                        const QByteArray &body, TokenCallback done);
    void refreshTokenAt(const QUrl &url, const QByteArray &contentType,
                        const QByteArray &body, TokenCallback done);

    void introspect(const QString &accessToken, IntrospectCallback done);
    void fetchSelfProfile(const QString &accessToken, ProfileCallback done);
    // Best-effort, fire-and-forget: no completion is surfaced.
    void revoke(const QString &token,
                const QString &tokenHintType = QStringLiteral("access_token"));

    void close();

    // 05-16 (POLH-02): drop every pooled keep-alive socket so the next
    // request follows the currently applied application proxy. Null-safe
    // before the first request and after close(), idempotent, and clears
    // ONLY the transport connection pool — no cookies, no cache contents.
    // This is a lifecycle hook: no proxy policy lives here.
    void clearConnectionCache()
    {
        if (network_ != nullptr) {
            network_->clearConnectionCache();
        }
    }

protected:
    // The single request seam. Protected so an offline test subclass can record
    // the production URL/verb/content type/body and retarget only the host.
    virtual QNetworkReply *makeRequest(const QUrl &url, const QByteArray &verb,
                                       const QByteArray &contentType, const QByteArray &body,
                                       const QByteArray &bearerToken);

private:
    void retireReply(QNetworkReply *reply);

    QNetworkAccessManager *network_;
    QSet<QNetworkReply *> activeReplies_;
};

} // namespace whisper::kick
