#pragma once

// The authenticated write seam (04-02 Task 1). A SEPARATE client from KickRest
// by design: KickRest's anonymous read path sends no credential, and teaching
// it about tokens would put a bearer on every channel lookup. KickWrite owns
// the documented write family (`POST /public/v1/chat`) and the authenticated
// captures the protocol freeze records.
//
// ISOLATION RULE: the endpoint strings for api.kick.com and id.kick.com live
// ONLY here and in KickAuth.cpp. No kick.com host appears outside src/kick/.
//
// The pure statics are the surface the offline fixtures drive. The QNAM path
// is exercised by the live --freeze-write capture and one real send; no test
// in the suite touches the network.

#include "kick/KickAuth.h"
#include "kick/KickTypes.h"

#include <QByteArray>
#include <QDateTime>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QSet>
#include <QString>
#include <QUrl>

#include <functional>
#include <optional>

namespace whisper::kick {

// 04-04: the by-id user document's profile (the frozen user-by-id.json — a
// request carrying `id=`). Deliberately a distinct name from the self-profile
// `/users` parse: the two documents differ in shape and provenance, so neither
// may borrow the other's reader. Name, avatar and id only (T-04-27) — no
// additional field is ever surfaced. The struct itself lives in KickAuth.h
// (namespace-level UserProfile) and is reused as a value type only.

// 04-04 (T-04-23): the channel-role document. `recognized` is true ONLY when
// the body carried a field this client positively understands; the captured
// /me document (04-02) is a 401 with no role field at all, so it stays false
// and the gate fails OPEN — affordances visible, the server's 403 the
// authority. `isModerator` is meaningful only when `recognized` is true.
struct ChannelMe
{
    bool recognized = false;
    bool isModerator = false;
};

// 04-04 (MODR-02): the follow-age answer, parsed ONLY through a field the
// capture proved. `available` false means no date may be rendered.
struct FollowState
{
    bool available = false;
    QDateTime since;
    bool sinceIsUtc = true;
};

class KickWrite : public QObject
{
    Q_OBJECT

public:
    using WriteCallback = std::function<void(WriteResult)>;

    // --freeze-write only: raw response bytes, unparsed (the caller redacts
    // and writes them). These helpers never enter the app's send path.
    struct CaptureResponse
    {
        int status = 0;
        QByteArray body;
        QString networkError;
    };
    using CaptureCallback = std::function<void(CaptureResponse)>;

    explicit KickWrite(QObject *parent = nullptr);
    ~KickWrite() override;

    KickWrite(const KickWrite &) = delete;
    KickWrite &operator=(const KickWrite &) = delete;

    // A callable, not a value: the controller refreshes tokens behind this
    // seam, and every request must read the CURRENT token.
    void setTokenProvider(std::function<QString()> provider);

    // ── Pure helpers — bytes in, typed values out; no I/O, no state ──────

    // {content, type:"user", broadcaster_user_id, reply_to_message_id?} —
    // built with QJsonDocument only (T-04-10: no string concatenation).
    // reply_to_message_id is omitted entirely when the uuid is empty.
    [[nodiscard]] static QByteArray buildSendBody(const QString &content,
                                                  UserId broadcasterUserId,
                                                  const QString &replyToUuid = {});

    // {"data":{"is_sent":true,"message_id":"<uuid>"}} → SendReceipt.
    // is_sent false (or absent) and an empty message_id are both nullopt:
    // the server did not accept the message, so nothing may be awaited.
    [[nodiscard]] static std::optional<SendReceipt> parseSendResponse(const QByteArray &body);

    // Maps a NON-SUCCESS response to the typed vocabulary; 200 and 204 are
    // NO-FAILURE and answer nullopt. Callers normally check success first, but
    // a classify() on a success status is well-defined rather than a lie.
    // 401→Unauthorized, 403→Forbidden, 404→NotFound, 400/422→InvalidRequest,
    // 429→RateLimited (retryAfterSeconds carried from Retry-After), 5xx→Server,
    // transport (status 0 / TLS handshake)→Network.
    [[nodiscard]] static std::optional<WriteError> classifyWriteFailure(
        int httpStatus, const QByteArray &body,
        QNetworkReply::NetworkError networkError = QNetworkReply::NoError,
        int retryAfterSeconds = 0);

    // POST /public/v1/chat. Completes exactly once unless close() aborts.
    // The reply is parsed by parseSendResponse; a 200 with is_sent:false is
    // InvalidRequest rather than a silent success.
    void sendMessage(const QString &content, UserId broadcasterUserId,
                     const QString &replyToId, WriteCallback done);

    // ── 04-04: profile, channel role, follow age ─────────────────────────

    // GET /public/v1/users?id={userId} — the by-id document, parsed through
    // parseUserByIdBody (never KickAuth::parseUserProfileBody: that reader is
    // derived from the self-profile document). name/avatar/id only.
    //
    // WR-04: the document is accepted ONLY when its parsed user_id exactly
    // equals `requestedUserId`. A mismatched row would otherwise enrich one
    // sender's card with another person's identity while the card's moderation
    // actions still target the requested sender. A non-positive request id is
    // rejected before any parsing.
    [[nodiscard]] static std::optional<UserProfile> parseUserByIdBody(
        const QByteArray &body, qint64 requestedUserId);
    using ProfileCallback =
        std::function<void(std::optional<UserProfile>, std::optional<WriteError>)>;
    void fetchUser(qint64 userId, ProfileCallback done);

    // GET kick.com/api/v2/channels/{slug}/me — the channel-role document. The
    // capture carries no role field, so recognized stays false; no field name
    // is guessed (T-04-23). The callback always fires with a value.
    [[nodiscard]] static ChannelMe parseChannelMeBody(const QByteArray &body);
    using ChannelMeCallback = std::function<void(ChannelMe)>;
    void requestChannelMe(const QString &slug, ChannelMeCallback done);

    // MODR-02 (04-16): the follow route is PROVEN —
    // GET kick.com/api/v2/channels/{slug}/users/{username} answers 200 with a
    // top-level `following_since` for a follower (empty for a non-follower,
    // 404 for an unknown name). followSinceField() is the one field the parser
    // reads; followSourceProven() is true only while that capture stands.
    [[nodiscard]] static bool followSourceProven();
    [[nodiscard]] static QString followSinceField();
    // Parses the channel-user document. Only `following_since` is consulted:
    // absent, null, empty, or unparsable all mean unavailable — never a date
    // borrowed from some other key.
    [[nodiscard]] static FollowState parseChannelUserBody(const QByteArray &body);
    [[nodiscard]] static FollowState parseFollowStateBody(const QByteArray &body,
                                                          const QString &sinceField);

    using FollowStateCallback =
        std::function<void(FollowState, std::optional<WriteError>)>;
    // GET kick.com/api/v2/channels/{slug}/users/{username} — anonymous.
    // Completes exactly once unless close() aborts. A 200 always answers a
    // FollowState (available or not); 404 and other failures carry WriteError.
    void fetchChannelFollowState(const QString &slug, const QString &username,
                                 FollowStateCallback done);

    // ── 04-04: moderation verbs (MODR-01) ────────────────────────────────
    // Pure builders — bytes in, typed values out; the tests assert on these.
    // {broadcaster_user_id, user_id, reason?, duration?} with `duration`
    // present ONLY when durationMinutes > 0 (omitted means permanent).
    [[nodiscard]] static QByteArray buildBanBody(qint64 broadcasterUserId, qint64 userId,
                                                 int durationMinutes, const QString &reason);
    [[nodiscard]] static QByteArray buildUnbanBody(qint64 broadcasterUserId, qint64 userId);
    // DELETE /public/v1/chat/{uuid}: the request carries NO body. Named so a
    // test can assert that explicitly (contrast: unban's DELETE must carry
    // its JSON body — Qt's body-less delete helper is never used).
    [[nodiscard]] static QByteArray buildDeleteBody();
    [[nodiscard]] static QUrl buildDeleteMessageUrl(const QString &uuid);

    // The three verbs; 200 and 204 are success (VoidResult). Every call
    // completes exactly once unless close() aborts.
    using VoidCallback = std::function<void(VoidResult)>;
    void deleteMessage(const QString &uuid, VoidCallback done);
    void banUser(qint64 broadcasterUserId, qint64 userId, int durationMinutes,
                 const QString &reason, VoidCallback done);
    void unbanUser(qint64 broadcasterUserId, qint64 userId, VoidCallback done);

    // ── Protocol-freeze captures (04-02 Task 1) ──────────────────────────
    // The documented request family, raw bytes out. captureFollowCandidate
    // is the ONE per-user route from the research's traversed family; its
    // job is to record an honest status, not to succeed.
    void captureSelfProfile(CaptureCallback done);
    void captureSend(const QString &content, UserId broadcasterUserId, CaptureCallback done);
    void captureMe(const QString &slug, CaptureCallback done);
    void captureIntrospect(CaptureCallback done);
    void captureUserById(qint64 userId, CaptureCallback done);
    void captureFollowCandidate(const QString &slug, qint64 userId, CaptureCallback done);
    // 04-16: the proven follow route, raw status/body out.
    void captureChannelUser(const QString &slug, const QString &username,
                            CaptureCallback done);
    // 04-06: the moderation ban route with the SHIPPING body, raw status/body
    // out. Diagnostic only (--live-ban-probe); it is non-destructive when the
    // target id does not exist.
    void captureBan(qint64 broadcasterUserId, qint64 userId, int durationMinutes,
                    const QString &reason, CaptureCallback done);

    // Idempotent teardown: aborts every in-flight reply without firing its
    // completion. GUI-thread-asserted.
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

private:
    QNetworkReply *makeRequest(const QUrl &url, const QByteArray &verb,
                               const QByteArray &contentType, const QByteArray &body,
                               qint64 timeoutMs);
    void retireReply(QNetworkReply *reply);
    void capture(const QUrl &url, const QByteArray &verb, const QByteArray &body,
                 CaptureCallback done);
    // 04-04: the ONE completion shape shared by the three moderation verbs.
    void runVoid(const QUrl &url, const QByteArray &verb, const QByteArray &body,
                 VoidCallback done);
    QString token() const;

    QNetworkAccessManager *network_ = nullptr;
    QSet<QNetworkReply *> activeReplies_;
    std::function<QString()> tokenProvider_;
};

} // namespace whisper::kick
