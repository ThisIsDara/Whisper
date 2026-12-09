#include "kick/KickChatSource.h"

#include "kick/KickMessageParser.h"
#include "kick/ws/CentrifugoTransport.h"
#include "ui/ThemeController.h"
#include "util/JsonNumbers.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QPointer>
#include <QRandomGenerator>
#include <QSet>
#include <QSettings>
#include <QStringList>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <optional>

namespace whisper::kick {

namespace {

// Live rows that arrive while a history backfill is in flight are buffered and
// shown after it. Only a page's worth is expected (the fetch has a transfer
// timeout), but a stalled/slow page on a fast channel must not grow without
// bound: cap the buffer and drop the oldest (the model trims the same way).
constexpr std::size_t kMaxPendingLiveRows = 2000;

// Number-or-string integer extraction — never trust field types on the
// wire (the recorded replies carry ids as numbers; leniency costs nothing).
std::optional<qint64> readInt(const QJsonObject &object, const char *key)
{
    return jsonInteger(object.value(QLatin1String(key)));
}

// Senders occasionally arrive without a usable identity color — the muted
// fallback keeps the row legible; the luminance floor then guarantees
// contrast exactly like every other row.
QColor defaultIdentityColor()
{
    return QColor(0x9A, 0x9A, 0xA2);
}

// 02-04: the STORED snippet bound. The header is context, never a wall
// (UI-SPEC: one elided line at the row width — the delegate elides
// visually); this bound keeps a very long parent message from doubling
// its full text into every reply row's immutable copy. The ellipsis is
// built with QString::fromUtf16 (the standing non-ASCII rule).
QString elidedSnippet(const QString &text)
{
    constexpr qsizetype kMaxSnippetChars = 120;
    if (text.size() <= kMaxSnippetChars) {
        return text;
    }
    return text.first(kMaxSnippetChars) + QString::fromUtf16(u"…");
}

// 261208-sub-badges: the chat feed only names a subscriber badge — the actual
// artwork is the CHANNEL's authored ladder. Replace the bundled placeholder
// with the highest tier the sender's month count qualifies for (the first
// tier when the wire carried no count). No ladder → the local SVG stays.
void applySubscriberBadgeArt(QVector<Message::Badge> &badges,
                             const QVector<SubscriberBadgeTier> &tiers)
{
    if (tiers.isEmpty()) {
        return;
    }
    for (Message::Badge &badge : badges) {
        if (badge.type.compare(QLatin1String("subscriber"), Qt::CaseInsensitive) != 0) {
            continue;
        }
        const SubscriberBadgeTier *chosen = &tiers.first();
        for (const SubscriberBadgeTier &tier : tiers) {
            if (tier.months <= badge.count) {
                chosen = &tier;
            } else {
                break; // ascending by months
            }
        }
        badge.imageUrl = chosen->imageUrl;
    }
}

QString subscriberBadgesToJson(const QVector<SubscriberBadgeTier> &tiers)
{
    QJsonArray array;
    for (const SubscriberBadgeTier &tier : tiers) {
        array.append(QJsonObject{
            {QStringLiteral("months"), tier.months},
            {QStringLiteral("imageUrl"), tier.imageUrl},
        });
    }
    return QString::fromUtf8(
        QJsonDocument(array).toJson(QJsonDocument::Compact));
}

QVector<SubscriberBadgeTier> subscriberBadgesFromJson(const QString &text)
{
    QVector<SubscriberBadgeTier> tiers;
    if (text.isEmpty()) {
        return tiers;
    }
    const QJsonDocument document = QJsonDocument::fromJson(text.toUtf8());
    if (!document.isArray()) {
        return tiers;
    }
    for (const QJsonValue &value : document.array()) {
        if (!value.isObject()) {
            continue;
        }
        const QJsonObject entry = value.toObject();
        const qint64 months = entry.value(QStringLiteral("months")).toInteger();
        const QString image = allowedSubscriberBadgeUrl(
            entry.value(QStringLiteral("imageUrl")).toString());
        if (months > 0 && !image.isEmpty()) {
            tiers.append(SubscriberBadgeTier{months, image});
        }
    }
    // The network path sorts (KickRest::subscriberBadgesFrom); the cached copy
    // must carry the same ascending contract `applySubscriberBadgeArt` relies
    // on when it stops at the first tier above the sender's month count.
    std::stable_sort(tiers.begin(), tiers.end(),
                     [](const SubscriberBadgeTier &a, const SubscriberBadgeTier &b) {
                         return a.months < b.months;
                     });
    return tiers;
}

// The one boundary crossing between the parser's wire kinds and the UI's
// event vocabulary (02-02): kick/ owns the names, chat/ owns the rows.
EventKind eventKindFor(PayloadKind kind)
{
    switch (kind) {
    case PayloadKind::Sub:
        return EventKind::Sub;
    case PayloadKind::GiftedSub:
        return EventKind::GiftedSub;
    case PayloadKind::Host:
        return EventKind::Host;
    default:
        return EventKind::None;
    }
}

// ── The feed pin events (02-03 Task 2, RESEARCH §3) ──────────────────
// The pin pair is BANNER STATE, never rows (Pattern 4): Created projects
// onto the pinned properties, Deleted clears them. Wire facts this reader
// encodes: the event name carries the App\Events\ prefix on the .v2 feed;
// the payload rides pub.data.data as EITHER an object or a JSON string
// (the parser seam's standing leniency); the payload's TOP LEVEL is the
// pin object itself — message plus pinnedBy (the FEED spelling) or
// pinned_by (the history spelling; one reader accepts the union, kicksdk's
// exact tolerance); and PinnedMessageDeletedEvent's data is IGNORED
// ENTIRELY — it may be an empty array, and a reader that required an
// object would drop every unpin (RESEARCH trap #2).
enum class PinEventKind {
    None,
    Created,
    Deleted,
};

struct FeedPinEvent {
    PinEventKind kind = PinEventKind::None;
    std::optional<PinnedInfo> pin; // Created only; nullopt = malformed
};

PinEventKind pinEventKindFrom(const QJsonObject &publicationData)
{
    const QString name = publicationData.value(QStringLiteral("event")).toString();
    if (name == QLatin1String("App\\Events\\PinnedMessageCreatedEvent")) {
        return PinEventKind::Created;
    }
    if (name == QLatin1String("App\\Events\\PinnedMessageDeletedEvent")) {
        return PinEventKind::Deleted;
    }
    return PinEventKind::None;
}

// pub.data.data as an object, whichever shape the wire chose.
QJsonObject pinPayloadFrom(const QJsonObject &publicationData)
{
    const QJsonValue data = publicationData.value(QStringLiteral("data"));
    if (data.isObject()) {
        return data.toObject();
    }
    if (data.isString()) {
        const QJsonDocument decoded =
            QJsonDocument::fromJson(data.toString().toUtf8());
        if (decoded.isObject()) {
            return decoded.object();
        }
    }
    return {};
}

// The feed pin: message.content plus pinnedBy|pinned_by.username — the
// same spelling union KickHistoryParser's history reader accepts, so the
// banner's source never matters.
std::optional<PinnedInfo> feedPinFrom(const QJsonObject &payload)
{
    PinnedInfo info;
    info.text = payload.value(QStringLiteral("message")).toObject()
                    .value(QStringLiteral("content")).toString();
    if (info.text.isEmpty()) {
        return std::nullopt; // malformed pin: no banner, never a strip
    }
    const QJsonObject pinner = payload.contains(QStringLiteral("pinnedBy"))
        ? payload.value(QStringLiteral("pinnedBy")).toObject()
        : payload.value(QStringLiteral("pinned_by")).toObject();
    info.author = pinner.value(QStringLiteral("username")).toString();
    return info;
}

std::optional<FeedPinEvent> parsePinPublication(const QByteArray &line)
{
    const auto document = QJsonDocument::fromJson(line);
    if (!document.isObject()) {
        return std::nullopt;
    }
    const QJsonObject publicationData = document.object()
        .value(QStringLiteral("push")).toObject()
        .value(QStringLiteral("pub")).toObject()
        .value(QStringLiteral("data")).toObject();
    const PinEventKind kind = pinEventKindFrom(publicationData);
    if (kind == PinEventKind::None) {
        return std::nullopt;
    }
    if (kind == PinEventKind::Deleted) {
        // The data is ignored entirely (it may be an empty array).
        return FeedPinEvent{PinEventKind::Deleted, std::nullopt};
    }
    return FeedPinEvent{PinEventKind::Created,
                        feedPinFrom(pinPayloadFrom(publicationData))};
}

} // namespace

KickChatSource::KickChatSource(QObject *parent)
    : ChatSource(parent)
    , rest_(this)
{
    // 04-02: the pending-echo sweep. Started only while pendingSends_ has
    // entries, so an idle source runs no timer.
    sendExpiryTimer_.setInterval(1000);
    connect(&sendExpiryTimer_, &QTimer::timeout, this,
            [this] { sweepPendingSends(); });
}

KickChatSource::~KickChatSource()
{
    // The BasicPubSubManager discipline: the app must stop() before the
    // source dies — every teardown race dies at this assert (Pitfall 6).
    Q_ASSERT(stopping_);
}

// ── The seam contract ─────────────────────────────────────────────────────

void KickChatSource::open(const OpenRequest &request)
{
    assertGuiThread();
    if (stopping_) {
        return; // app teardown in progress — no new sessions
    }

    // Enter-supersedes: abort in-flight REST (close() drops every
    // completion), drop the transport with its signals detached, and bump
    // the session so any queued callback goes stale — the 01-01 contract
    // carried across real async stages. A user-initiated open is a fresh
    // session: the terminal ladder and outage bookkeeping start over.
    ++sessionId_;
    rest_.close();
    write_.close();       // abort any in-flight send with its completion dropped
    clearPendingSends();  // no uuid from the previous session may leak forward
    // 04-04: the role verdict belongs to the channel we left — reset to the
    // fail-open default and allow one fresh role fetch this session.
    modRoleRequested_ = false;
    setModPowers(false, false);
    userId_ = UserId{};   // the broadcaster id belongs to the channel we left
    subscriberBadges_.clear(); // and so does its subscriber badge ladder
    teardownTransport();
    backoff_.reset();
    dropStartedMs_ = 0;
    markerSeen_ = false;
    // 02-03: one history page per open (D2-11) — a fresh open owes no
    // fetch and buffers nothing. The previous channel's pin is stale the
    // moment a new open starts: the banner resets here and re-projects
    // only when this open's page (or a live pin event) carries one.
    historyRequested_ = false;
    backfillPending_ = false;
    pendingLiveRows_.clear();
    clearPinned();
    connectTtlSeconds_ = 0;
    connectPingSeconds_ = 0;
    sustainedRowsInserted_ = 0;
    reconnectPending_ = false;
    terminalLadder_.noteSuccess();
    model_->clear();
    // 05-04 (D5-10): a fresh source session starts with an EMPTY set of
    // confirmed own-send ids. Only this open and teardown reset it —
    // reconnects and identity changes inside the session never do.
    model_->clearOwnMessageIds();
    channel_->clear();
    // Every transition below flows through setState/markConnected — the
    // seam's stateChanged signal (D-13 chip vocabulary) is the ONLY way QML
    // ever learns the connection state.
    setState(ChatSource::State::Connecting);
    clientUuid_ = QUuid::createUuid(); // fresh client identity per open

    if (request.chatroomId) {
        // WR-05, guarded at the seam (Qt's IntValidator accepts "0" as
        // Intermediate, so the QML field can hold it — and any non-QML
        // caller could send it regardless): a non-positive manual ID is a
        // notfound-style reject, never a full descriptor→JWT→connect→
        // chatrooms.0.v2 bring-up against a meaningless id — the same
        // discipline readIdCache already applies to garbage entries.
        if (*request.chatroomId <= 0) {
            failLookup(QStringLiteral("notfound"));
            return;
        }
        // Manual-ID rung (D-09 ladder top): lookup skipped entirely,
        // best-effort by contract (Pitfall 5 — Kick accepts nonexistent
        // IDs silently; the .v2 subscribe reply is the ONLY marker). The
        // channel id is unknown here: the channelless descriptor serves,
        // and the three chatroom feeds subscribe (the channel_* feeds
        // encode the channel id this rung does not have).
        slug_.clear();
        channelId_ = ChannelId{0};
        chatroomId_ = ChatroomId{*request.chatroomId};
        // 05-02 (D5-05, A05-DEGRADED-STATUS): the manual-ID rung has neither a
        // channel snapshot nor a channel feed, so its status is explicitly
        // UNKNOWN — never inherited from the channel this source last held.
        resetStatusState();
        beginBringup();
        return;
    }

    slug_ = request.slug;
    startLookup(slug_);
}

void KickChatSource::close()
{
    assertGuiThread();
    ++sessionId_;
    rest_.close();       // aborts in-flight replies without firing completions
    write_.close();
    clearPendingSends();
    // 04-04: a closed source has no role — back to the fail-open default.
    modRoleRequested_ = false;
    setModPowers(false, false);
    subscriberBadges_.clear();
    teardownTransport(); // detached + closed NOW, destroyed deferred — no stray closed()
    reconnectPending_ = false; // the pending retry died with this session
    dropStartedMs_ = 0;
    markerSeen_ = false;
    historyRequested_ = false;
    backfillPending_ = false;
    pendingLiveRows_.clear();
    // A closed source shows no banner: the pin is channel state, and the
    // channel is gone. Reopens re-project from their own page (02-03).
    clearPinned();
    // 05-01 (D5-03): status is channel state too — close() (and therefore
    // stop()) returns the pane to UNKNOWN, dropping any coalesced viewer work
    // so a stale count can never reappear after the channel is gone.
    resetStatusState();
    model_->clear();
    // 05-04 (D5-10): session teardown drops the confirmed own-send ids — the
    // memo is session-scoped, never persisted, never carried to a new session.
    model_->clearOwnMessageIds();
    channel_->clear();
    setState(ChatSource::State::Idle);
}

void KickChatSource::stop()
{
    assertGuiThread();
    if (stopping_) {
        return; // idempotent (the BasicPubSubManager rule)
    }
    stopping_ = true;
    write_.close();
    close();
}

// ── Send path (04-02 SEND-02, amended 04-05) ─────────────────────────────
// The owner's amendment: a send inserts ONE dimmed pending row IMMEDIATELY,
// in the same event-loop turn as the Enter. The server's returned uuid is
// recorded, and the echoed WebSocket frame is STILL the only authority that
// flips the row to confirmed (resolvePending in place — never a second row).
// A failure or an expired (never-confirmed) send drops the row.

void KickChatSource::setSelfIdentity(const QString &displayName, qint64 userId)
{
    selfDisplayName_ = displayName;
    selfUserId_ = userId;
}

void KickChatSource::sendMessage(const QString &text, const QString &replyToId)
{
    assertGuiThread();
    if (stopping_) {
        return; // app teardown in progress — nothing may start
    }
    // CR-02: mint and announce ownership BEFORE preflight can fail
    // synchronously. Start is emitted exactly once per logical send; a retry
    // never announces a second submission.
    const QString requestId = beginSendRequest();
    // 2026-12-02 emote fix: the typed body may name a genuine Kick emote. Kick
    // stores an emote only when the body carries its [emote:id:name] token, so
    // the model's rewriter (bound to the catalog) produces the wire body. The
    // typed text stays the composer's restore payload.
    const QString body = model_ ? model_->rewriteOutgoingBody(text) : text;
    // Pre-flight: empty-after-trim and either cap fail before any request. The
    // server stays the final judge; this is the local half (T-04-16). These
    // rejections NEVER create a row. Both bodies are checked: the token form is
    // longer than what the user saw.
    if (text.trimmed().isEmpty() || !whisper::withinLimits(text)
        || !whisper::withinLimits(body)) {
        Q_EMIT sendFailed(requestId, QStringLiteral("invalid"), text);
        return;
    }
    if (userId_.value <= 0) {
        // The broadcaster id is unknown (manual-ID rung, or a lookup that never
        // produced it): a type:"user" send cannot be built. Honest reject.
        Q_EMIT sendFailed(requestId, QStringLiteral("invalid"), text);
        return;
    }

    // 04-05 no-cooldown ruling (2026-11-24): NO one-send gate. A second send
    // while the first is still confirming is a normal, supported case — the
    // owner sent b/Enter and c/Enter behind a/Enter and refused to wait. Each
    // send gets its own optimistic row and its own pendingSends_ entry.

    // 04-05: the optimistic row. Author = the signed-in display name (empty
    // when signed out — never fabricated); a muted default color (the echo
    // replaces it with the real floored color); the typed text; the WIRE
    // body's segments, so a picked/typed emote is already an image in the
    // pending row instead of waiting for the echo; no wire id
    // (the server's uuid arrives on the echo); the reply context resolved
    // through the SAME resolveReply path a confirmed row uses, so the thread
    // header is present from the first paint; the signed-in user id so the
    // card/menu identity is correct.
    const Message::ReplyContext reply =
        resolveReply(replyToId, QString(), QString(), {});
    std::optional<qint64> sender;
    if (selfUserId_ > 0) {
        sender = selfUserId_;
    }
    const QString localId = model_->appendPendingChat(Message::chat(
        selfDisplayName_, defaultIdentityColor(), text, Provenance::Live,
        std::nullopt, reply, {}, splitSegments(body), sender));
    startSend(body, text, replyToId, false, localId, requestId);
}

void KickChatSource::startSend(const QString &body, const QString &restoreText,
                               const QString &replyToId, bool retried,
                               const QString &localId, const QString &requestId)
{
    if (!retried) {
        // One begin per LOGICAL send: a 401 -> refresh -> resend retries the
        // send already counted, so it must not add a second in-flight unit.
        beginSend();
    }
    const quint64 session = sessionId_;
    requestSendMessage(body, userId_, replyToId,
                       [this, session, body, restoreText, replyToId, retried, localId,
                        requestId](WriteResult result) mutable {
        handleSendResult(std::move(result), session, body, restoreText, replyToId, retried,
                         localId, requestId);
    });
}

void KickChatSource::handleSendResult(WriteResult result, quint64 session,
                                      const QString &body, const QString &restoreText,
                                      const QString &replyToId, bool retried,
                                      const QString &localId,
                                      const QString &requestId)
{
    if (stopping_ || session != sessionId_) {
        return; // superseded: this resolution belongs to a dead session
    }
    if (result.has_value()) {
        // G-04-2 ordering race: Kick publishes the message server-side, so the
        // WebSocket echo and this HTTP reply travel independently and EITHER
        // may arrive first. When the echo wins, handleLine found no
        // pendingSends_ entry for it and appended the authoritative row
        // normally (the server's uuid, identity color, and segments). That row
        // IS the message; the dimmed optimistic row is now a duplicate that no
        // second echo can ever resolve. Drop it and settle the send here — if
        // we armed pendingSends_ for an echo already consumed, the 15 s sweep
        // would later report "unconfirmed" for a send that visibly succeeded
        // and hold the composer locked the entire time.
        if (isEchoDuplicate(result->messageId)) {
            model_->removeById(localId); // echoed row is the message — keep it
            endSend();
            Q_EMIT sendEchoConfirmed(requestId);
            Q_EMIT sendSucceeded(requestId);
            return;
        }
        // The normal order: the reply beat the echo. The returned uuid is the
        // only wire identity a send may hold on to; the echo carrying it is the
        // only authority that flips the row. Keep the row pending (dimmed)
        // until then — do NOT resolve here. The TYPED body is kept so the
        // expiry sweep can hand the exact lost text back to the composer.
        pendingSends_.insert(result->messageId,
                             PendingSend{requestId, localId, restoreText,
                                         QDateTime::currentMSecsSinceEpoch()});
        if (!sendExpiryTimer_.isActive()) {
            sendExpiryTimer_.start();
        }
        return;
    }

    const WriteError &error = result.error();
    if (error.reason == WriteFailure::Unauthorized && !retried) {
        // Exactly one refresh, exactly one retry, then surface unauthorized
        // (T-04-15). The optimistic row stays put across the refresh+retry
        // (the send is still in flight); only a FINAL failure drops it.
        if (!refreshHandler_) {
            model_->removeById(localId);
            endSend();
            Q_EMIT sendFailed(requestId, QStringLiteral("unauthorized"), restoreText);
            return;
        }
        refreshHandler_([this, alive = QPointer<KickChatSource>(this), session,
                         body, restoreText, replyToId, localId,
                         requestId](bool ok) {
            // A token refresh parks this callback in AuthController, which
            // outlives the source: closing the tab (or a proxy reopen) frees
            // us before the refresh returns. The QPointer turns that stale
            // invocation into a no-op instead of a use-after-free.
            if (!alive || alive->stopping_ || session != alive->sessionId_) {
                return;
            }
            if (!ok) {
                model_->removeById(localId);
                endSend();
                Q_EMIT sendFailed(requestId, QStringLiteral("unauthorized"), restoreText);
                return;
            }
            // Re-send the SAME wire body: the rewriter never runs twice, so a
            // token can never be wrapped again.
            startSend(body, restoreText, replyToId, true, localId, requestId);
        });
        return;
    }
    // Every other write failure: drop the row BEFORE reporting, so a failure
    // never leaves a dimmed row behind.
    model_->removeById(localId);
    endSend();
    Q_EMIT sendFailed(requestId, reasonForWriteFailure(error.reason), restoreText);
}

QString KickChatSource::reasonForWriteFailure(WriteFailure failure)
{
    switch (failure) {
    case WriteFailure::Unauthorized:
        return QStringLiteral("unauthorized");
    case WriteFailure::Forbidden:
        return QStringLiteral("forbidden");
    case WriteFailure::RateLimited:
        return QStringLiteral("rate-limited");
    case WriteFailure::InvalidRequest:
    case WriteFailure::NotFound:
        return QStringLiteral("invalid");
    case WriteFailure::Server:
    case WriteFailure::Network:
        return QStringLiteral("network");
    }
    return QStringLiteral("network");
}

// ── 04-04: the card's read requests ──────────────────────────────────────

void KickChatSource::requestUserProfile(qint64 userId)
{
    assertGuiThread();
    if (stopping_ || userId <= 0) {
        Q_EMIT userProfileFailed(userId, QStringLiteral("notfound"));
        return;
    }
    const quint64 session = sessionId_;
    // WR-03: one guarded read. Both the refresh completion and the GET
    // completion re-check the session, so a stale refresh can neither issue a
    // read for a dead/retargeted session nor emit identity into it.
    auto fetch = [this, session, userId] {
        if (stopping_ || session != sessionId_) {
            return;
        }
        requestUserProfileById(
            userId,
            [this, session, userId](std::optional<UserProfile> profile,
                                    std::optional<WriteError> error) {
                if (stopping_ || session != sessionId_) {
                    return; // superseded: the answer belongs to a dead session
                }
                if (profile.has_value()) {
                    Q_EMIT userProfileReady(userId, profile->name, profile->avatarUrl);
                    return;
                }
                QString reason = QStringLiteral("network");
                if (error.has_value()) {
                    if (error->reason == WriteFailure::NotFound) {
                        reason = QStringLiteral("notfound");
                    } else if (error->reason == WriteFailure::Unauthorized) {
                        reason = QStringLiteral("unauthorized");
                    }
                }
                Q_EMIT userProfileFailed(userId, reason);
            });
    };

    if (!refreshHandler_) {
        // No refresh seam installed (offline/test sources): keep the direct
        // read. Production always installs the handler at composition time.
        fetch();
        return;
    }
    // Refresh FIRST. A refusal is the honest unauthorized answer and issues no
    // profile GET; a success (or a still-valid token's immediate callback)
    // proceeds with exactly one guarded read.
    refreshHandler_([this, alive = QPointer<KickChatSource>(this), session,
                     userId, fetch](bool ok) {
        // See startSend: the refresh waiter can outlive this source.
        if (!alive || alive->stopping_ || session != alive->sessionId_) {
            return; // stale refresh: no GET, no signal
        }
        if (!ok) {
            Q_EMIT userProfileFailed(userId, QStringLiteral("unauthorized"));
            return;
        }
        fetch();
    });
}

void KickChatSource::requestFollowAge(qint64 userId, const QString &username)
{
    assertGuiThread();
    // 04-16: the proven route is channel+name scoped and anonymous. A source
    // with no channel or an empty author has nothing to ask, so it answers
    // unavailable at once (the card's one explicit line).
    if (stopping_ || userId <= 0 || slug_.isEmpty() || username.isEmpty()) {
        Q_EMIT followAgeUnavailable(userId);
        return;
    }
    const quint64 session = sessionId_;
    write_.fetchChannelFollowState(
        slug_, username,
        [this, session, userId](FollowState state, std::optional<WriteError> error) {
            if (stopping_ || session != sessionId_) {
                return; // superseded: no signal reaches a newer card
            }
            if (state.available) {
                const QDateTime since = state.sinceIsUtc ? state.since.toLocalTime()
                                                         : state.since;
                Q_EMIT followAgeReady(userId, QStringLiteral("Following since ")
                                                  + since.toString(QStringLiteral("yyyy-MM-dd")));
                return;
            }
            Q_UNUSED(error);
            Q_EMIT followAgeUnavailable(userId);
        });
}

void KickChatSource::fetchChannelRole()
{
    assertGuiThread();
    if (modRoleRequested_ || stopping_ || slug_.isEmpty()) {
        return;
    }
    // The role document is authenticated; without a bearer there is nothing
    // to ask and the gate keeps its fail-open default.
    if (!tokenProvider_ || tokenProvider_().isEmpty()) {
        return;
    }
    modRoleRequested_ = true;
    const quint64 session = sessionId_;
    write_.requestChannelMe(slug_, [this, session](ChannelMe me) {
        if (stopping_ || session != sessionId_) {
            return; // superseded
        }
        setModPowers(me.recognized, me.isModerator);
    });
}

// ── 04-04: moderation verbs ──────────────────────────────────────────────

void KickChatSource::requestSendMessage(const QString &content,
                                        UserId broadcasterUserId,
                                        const QString &replyToId,
                                        KickWrite::WriteCallback done)
{
    write_.sendMessage(content, broadcasterUserId, replyToId, std::move(done));
}

void KickChatSource::requestUserProfileById(qint64 userId,
                                            KickWrite::ProfileCallback done)
{
    write_.fetchUser(userId, std::move(done));
}

void KickChatSource::requestDeleteMessage(const QString &uuid,
                                          KickWrite::VoidCallback done)
{
    write_.deleteMessage(uuid, std::move(done));
}

void KickChatSource::requestBanUser(qint64 broadcasterUserId, qint64 userId,
                                    int durationMinutes, const QString &reason,
                                    KickWrite::VoidCallback done)
{
    write_.banUser(broadcasterUserId, userId, durationMinutes, reason,
                   std::move(done));
}

void KickChatSource::requestUnbanUser(qint64 broadcasterUserId, qint64 userId,
                                      KickWrite::VoidCallback done)
{
    write_.unbanUser(broadcasterUserId, userId, std::move(done));
}

QString KickChatSource::reasonForModerationFailure(const WriteError &error)
{
    switch (error.reason) {
    case WriteFailure::Forbidden:
        return QStringLiteral("forbidden");
    case WriteFailure::RateLimited:
        return QStringLiteral("rate-limited");
    case WriteFailure::Unauthorized:
        return QStringLiteral("unauthorized");
    case WriteFailure::InvalidRequest:
    case WriteFailure::NotFound:
        // A SERVER rejection is not the same fact as a missing local target.
        // Kick returns 400 for actions it refuses (for example, moderating
        // another moderator); calling that "no longer available" sent the
        // owner hunting for a client bug that was not there. Local preflight
        // guards still emit "invalid" directly and keep the old copy.
        return error.httpStatus > 0 ? QStringLiteral("rejected")
                                    : QStringLiteral("invalid");
    case WriteFailure::Server:
    case WriteFailure::Network:
        return QStringLiteral("network");
    }
    return QStringLiteral("unknown");
}

void KickChatSource::startModeration(
    const QString &verb, qint64 targetUserId,
    const QString &correlatedRequestId,
    std::function<void(KickWrite::VoidCallback)> request,
    std::function<bool()> onSuccess, bool retried,
    const QString &deleteRequestId)
{
    const quint64 session = sessionId_;
    auto emitResolved = [this, deleteRequestId, correlatedRequestId,
                         targetUserId, verb](bool ok, const QString &reason) {
        if (!deleteRequestId.isEmpty()) {
            Q_EMIT deleteMessageResolved(deleteRequestId, ok, reason);
        } else {
            Q_EMIT moderationResolved(correlatedRequestId, targetUserId, verb,
                                      ok, reason);
        }
    };
    request([this, session, verb, targetUserId, correlatedRequestId, request,
             onSuccess, retried, deleteRequestId, emitResolved](
                VoidResult result) mutable {
        if (stopping_ || session != sessionId_) {
            return; // superseded: this resolution belongs to a dead session
        }
        if (result.has_value()) {
            const bool applied = !onSuccess || onSuccess();
            emitResolved(applied,
                         applied ? QString() : QStringLiteral("invalid"));
            if (applied) {
                Q_EMIT moderationSucceeded(verb);
            } else {
                Q_EMIT moderationFailed(QStringLiteral("invalid"));
            }
            return;
        }

        const WriteError &error = result.error();
        if (error.reason == WriteFailure::Unauthorized && !retried && refreshHandler_) {
            // Exactly one refresh, exactly one retry, then surface unauthorized.
            refreshHandler_([this, alive = QPointer<KickChatSource>(this),
                             session, verb, targetUserId,
                             correlatedRequestId, request, onSuccess,
                             deleteRequestId, emitResolved](bool ok) {
                // See startSend: the refresh waiter can outlive this source.
                if (!alive || alive->stopping_ || session != alive->sessionId_) {
                    return;
                }
                if (!ok) {
                    emitResolved(false, QStringLiteral("unauthorized"));
                    Q_EMIT moderationFailed(QStringLiteral("unauthorized"));
                    return;
                }
                startModeration(verb, targetUserId, correlatedRequestId,
                                request, onSuccess, true, deleteRequestId);
            });
            return;
        }
        // Forbidden is the server's authoritative permission verdict — never
        // turned into a client-side authority decision.
        const QString reason = reasonForModerationFailure(error);
        emitResolved(false, reason);
        Q_EMIT moderationFailed(reason);
    });
}

void KickChatSource::deleteMessage(const QString &messageId)
{
    assertGuiThread();
    const QString requestId = beginDeleteRequest(messageId);
    if (stopping_ || messageId.isEmpty()) {
        Q_EMIT deleteMessageResolved(requestId, false, QStringLiteral("invalid"));
        Q_EMIT moderationFailed(QStringLiteral("invalid"));
        return;
    }
    const QString uuid = messageId;
    const quint64 deleteSequence = serverDeleteSequence_;
    startModeration(
        QStringLiteral("delete"), 0, QString(),
        [this, uuid](KickWrite::VoidCallback done) mutable {
            requestDeleteMessage(uuid, std::move(done));
        },
        [this, uuid, deleteSequence] {
            // Capture event-first evidence BEFORE this HTTP callback records
            // its own observation. HTTP success suppresses later publication,
            // but only a prior WebSocket-tagged observation can authorize an
            // idempotent success for an already-absent target.
            const bool eventAlreadyApplied =
                serverDeleteObservedAfter(uuid, deleteSequence);
            const bool removed = applyServerDelete(uuid, false);
            return removed || (eventAlreadyApplied && !isEchoDuplicate(uuid));
        },
        false, requestId);
}

void KickChatSource::banUser(qint64 userId, int durationMinutes, const QString &reason)
{
    assertGuiThread();
    if (stopping_) {
        return; // app teardown in progress — no new moderation request
    }
    const QString verb = durationMinutes > 0 ? QStringLiteral("timeout")
                                             : QStringLiteral("ban");
    const QString requestId = beginModerationRequest(userId, verb);
    // The broadcaster id comes from the successful lookup (three-ID rule).
    if (userId <= 0 || userId_.value <= 0) {
        Q_EMIT moderationResolved(requestId, userId, verb, false,
                                  QStringLiteral("invalid"));
        Q_EMIT moderationFailed(QStringLiteral("invalid"));
        return;
    }
    const qint64 broadcaster = userId_.value;
    // No row is inserted here: the feed event is the record (the notice row
    // arrives through handleLine's UserBannedEvent claim).
    startModeration(
        verb, userId, requestId,
        [this, broadcaster, userId, durationMinutes, reason](KickWrite::VoidCallback done) mutable {
            requestBanUser(broadcaster, userId, durationMinutes, reason,
                           std::move(done));
        },
        {},
        false, QString());
}

void KickChatSource::unbanUser(qint64 userId)
{
    assertGuiThread();
    if (stopping_) {
        return; // app teardown in progress — no new moderation request
    }
    const QString requestId =
        beginModerationRequest(userId, QStringLiteral("unban"));
    if (userId <= 0 || userId_.value <= 0) {
        Q_EMIT moderationResolved(requestId, userId, QStringLiteral("unban"),
                                  false, QStringLiteral("invalid"));
        Q_EMIT moderationFailed(QStringLiteral("invalid"));
        return;
    }
    const qint64 broadcaster = userId_.value;
    startModeration(
        QStringLiteral("unban"), userId, requestId,
        [this, broadcaster, userId](KickWrite::VoidCallback done) mutable {
            requestUnbanUser(broadcaster, userId, std::move(done));
        },
        {},
        false, QString());
}

void KickChatSource::sweepPendingSends()
{
    assertGuiThread();
    if (pendingSends_.isEmpty()) {
        sendExpiryTimer_.stop();
        return;
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();

    // G-04-4: a dropped or reconnecting socket is exactly when an echo is most
    // likely to be late (the frame is not replayed across the gap). Expiring
    // during an outage produces the false "Message may not have reached chat."
    // reported for a message Kick HAD accepted — so the window only measures
    // CONNECTED time: while the transport is down, every deadline is pushed
    // forward and nothing expires.
    if (state() != ChatSource::State::Connected) {
        for (auto it = pendingSends_.begin(); it != pendingSends_.end(); ++it) {
            if (!it.value().verifying) {
                it.value().sentAtMs = now;
            }
        }
        return;
    }

    bool expiredAny = false;
    bool stillTiming = false;
    for (auto it = pendingSends_.begin(); it != pendingSends_.end(); ++it) {
        if (it.value().verifying) {
            continue; // awaiting the verification page, not the clock
        }
        if (now - it.value().sentAtMs >= sendExpiryMs_) {
            // G-04-5: the echo never arrived. Do NOT declare failure yet —
            // the row stays dimmed and the send stays in flight while ONE
            // history page proves whether Kick published it.
            it.value().verifying = true;
            expiredAny = true;
        } else {
            stillTiming = true;
        }
    }
    if (expiredAny) {
        beginSendVerification();
    }
    if (!stillTiming) {
        // Nothing is left on the clock; the in-flight page settles the rest.
        sendExpiryTimer_.stop();
    }
}

void KickChatSource::beginSendVerification()
{
    assertGuiThread();
    bool anyVerifying = false;
    for (const PendingSend &entry : pendingSends_) {
        if (entry.verifying) {
            anyVerifying = true;
            break;
        }
    }
    if (!anyVerifying || verificationInFlight_) {
        return; // a page already in flight covers every verifying entry
    }
    // The manual-chatroom-ID rung has no channel id, so there is no readable
    // page to ask: settle the honest way instead of fetching an unanswerable
    // URL. A fetched page that fails to arrive takes the same path below.
    if (channelId_.value <= 0) {
        handleVerificationResult(HistoryResult{std::unexpected(HistoryError{
            FailureReason::NotFound, 0,
            QStringLiteral("send verification requires a positive channel id")})});
        return;
    }
    verificationInFlight_ = true;
    requestVerificationHistory();
}

void KickChatSource::requestVerificationHistory()
{
    const quint64 session = sessionId_;
    rest_.fetchHistory(channelId_, [this, session](HistoryResult result) {
        deliverVerificationResult(std::move(result), session);
    });
}

void KickChatSource::deliverVerificationResult(HistoryResult result,
                                               quint64 requestSession)
{
    if (stopping_ || requestSession != sessionId_) {
        // Superseded: clearPendingSends already dropped every verifying row,
        // so the answer belongs to nobody.
        verificationInFlight_ = false;
        return;
    }
    verificationInFlight_ = false;
    handleVerificationResult(std::move(result));
}

void KickChatSource::handleVerificationResult(HistoryResult result)
{
    assertGuiThread();

    // The wire id the POST returned is the SAME id the readable page carries,
    // so verification is an exact lookup — never a text/timestamp guess (two
    // identical bodies in one burst can never be told apart that way).
    const HistoryPage *page = result.has_value() ? &result.value() : nullptr;

    // Snapshot the verifying set first: settling mutates the very map.
    QStringList verifying;
    for (auto it = pendingSends_.cbegin(); it != pendingSends_.cend(); ++it) {
        if (it.value().verifying) {
            verifying.append(it.key());
        }
    }

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (const QString &wireId : verifying) {
        const PendingSend send = pendingSends_.take(wireId);

        const HistoryMessage *hit = page ? findHistoryRowById(*page, wireId) : nullptr;
        if (hit != nullptr) {
            // Exact history confirmation owns the same session-scoped wire id
            // as a live echo. Remember it before any row settlement so later
            // reply-parent-id-only mention classification sees the same set.
            model_->rememberOwnMessageId(wireId);
            // It IS in the channel — only the frame was missed. Flip the
            // dimmed row in place with the authoritative identity, exactly as
            // the echo would have, and keep it replyable in the ring.
            const QColor identity = hit->rawIdentityColor.isValid()
                ? hit->rawIdentityColor
                : defaultIdentityColor();
            QVector<Message::Badge> badges = hit->badges;
            applySubscriberBadgeArt(badges, subscriberBadges_);
            auto row = Message::chat(hit->author,
                                     ThemeController::floorIdentityColor(identity),
                                     hit->displayText, Provenance::Live,
                                     hit->messageId,
                                     resolveReply(hit->replyParentId, hit->replyAuthor,
                                                  hit->replySnippet, hit->replySegments),
                                     std::move(badges), hit->segments, hit->senderUserId);
            // G-04-6: the message may ALREADY be in chat — an echo that won
            // the race against the POST reply, or a backfill page that landed
            // late. Flipping the dimmed row then shows the same message twice.
            // The copy already in chat is the message; drop the dimmed one.
            if (isEchoDuplicate(wireId)) {
                model_->removeById(send.localId);
            } else if (model_->resolvePending(send.localId, row)) {
                channel_->append(row);
            } else {
                // The optimistic row is gone (a cap trim): show the message
                // that demonstrably landed rather than losing it.
                appendOrBufferLive(row);
            }
            // Verification is a distinct authority from the live echo. It
            // settles this request's optimistic row and reply ownership without
            // claiming that an echo frame arrived.
            endSend();
            Q_EMIT sendSucceeded(send.requestId);
            continue;
        }

        // The page does not carry it (never published, or already older than
        // one page): the honest failure — drop the dimmed row and hand the
        // exact body back, each send its own.
        model_->removeById(send.localId);
        tombstone(wireId, send.text, now);
        endSend();
        Q_EMIT sendFailed(send.requestId, QStringLiteral("unconfirmed"), send.text);
    }

    pruneTombstones(now);
    // Sends may have started while the page was in flight; the sweep only
    // re-arms itself from handleSendResult, so keep its clock alive here.
    if (!pendingSends_.isEmpty() && !sendExpiryTimer_.isActive()) {
        sendExpiryTimer_.start();
    }
}

void KickChatSource::tombstone(const QString &messageId, const QString &text, qint64 nowMs)
{
    // G-04-4: bounded memory for late echoes. A slow socket can echo minutes
    // late; 32 entries / 10 minutes covers any real burst and nothing more.
    if (messageId.isEmpty()) {
        return;
    }
    expiredSends_.insert(messageId, ExpiredSend{text, nowMs});
    pruneTombstones(nowMs);
}

void KickChatSource::pruneTombstones(qint64 nowMs)
{
    for (auto it = expiredSends_.begin(); it != expiredSends_.end();) {
        if (nowMs - it.value().expiredAtMs >= kTombstoneTtlMs) {
            it = expiredSends_.erase(it);
        } else {
            ++it;
        }
    }
    while (expiredSends_.size() > kMaxTombstones) {
        auto oldest = expiredSends_.begin();
        for (auto it = expiredSends_.begin(); it != expiredSends_.end(); ++it) {
            if (it.value().expiredAtMs < oldest.value().expiredAtMs) {
                oldest = it;
            }
        }
        expiredSends_.erase(oldest);
    }
}

void KickChatSource::rememberServerDelete(const QString &messageId, bool fromWebSocket)
{
    if (messageId.isEmpty()) {
        return;
    }
    ++serverDeleteSequence_;
    const auto existing = serverDeleteObservations_.constFind(messageId);
    const bool alreadyObservedOverWebSocket =
        existing != serverDeleteObservations_.cend() && existing.value().fromWebSocket;
    serverDeleteObservations_.insert(
        messageId,
        ServerDeleteObservation{serverDeleteSequence_,
                               fromWebSocket || alreadyObservedOverWebSocket});
    while (serverDeleteObservations_.size() > kMaxServerDeleteObservations) {
        auto oldest = serverDeleteObservations_.cbegin();
        for (auto it = serverDeleteObservations_.cbegin();
             it != serverDeleteObservations_.cend(); ++it) {
            if (it.value().sequence < oldest.value().sequence) {
                oldest = it;
            }
        }
        serverDeleteObservations_.erase(oldest);
    }
}

bool KickChatSource::serverDeleteObserved(const QString &messageId) const
{
    return !messageId.isEmpty()
           && serverDeleteObservations_.contains(messageId);
}

bool KickChatSource::serverDeleteObservedAfter(const QString &messageId,
                                               quint64 requestSequence) const
{
    if (messageId.isEmpty()) {
        return false;
    }
    const auto it = serverDeleteObservations_.constFind(messageId);
    return it != serverDeleteObservations_.cend()
           && it.value().sequence > requestSequence
           && it.value().fromWebSocket;
}

bool KickChatSource::applyServerDelete(const QString &messageId, bool fromWebSocket)
{
    if (messageId.isEmpty()) {
        return false;
    }

    // Remember first so no synchronous model signal or later publication can
    // race the observation. HTTP-tagged entries suppress publication but do
    // not masquerade as event-first success evidence.
    rememberServerDelete(messageId, fromWebSocket);
    bool removed = model()->removeByIdEverywhere(messageId);

    // A live row buffered behind initial history is also a real local copy.
    // Purge every exact match now; flushPendingLiveRows keeps a second ledger
    // guard for any future insertion path.
    for (auto it = pendingLiveRows_.begin(); it != pendingLiveRows_.end();) {
        const std::optional<QString> &id = (*it)->messageId();
        if (id.has_value() && *id == messageId) {
            it = pendingLiveRows_.erase(it);
            removed = true;
        } else {
            ++it;
        }
    }
    return removed;
}

void KickChatSource::clearPendingSends()
{
    // Every teardown caller (open/close/stop) closes the write seam right
    // before this, which drops its in-flight completion: no echo or failure can
    // ever arrive afterwards to resolve these rows. Remove each optimistic row
    // and reset the in-flight count now — otherwise dimmed rows and
    // sendPending=true would survive the whole tab session.
    for (auto it = pendingSends_.cbegin(); it != pendingSends_.cend(); ++it) {
        model_->removeById(it.value().localId);
    }
    pendingSends_.clear();
    expiredSends_.clear(); // G-04-4: a session change invalidates every tombstone
    serverDeleteObservations_.clear();
    serverDeleteSequence_ = 0;
    verificationInFlight_ = false; // G-04-5: the page belongs to the dead session
    sendExpiryTimer_.stop();
    resetSendState();
    // Every reset (including a same-source reopen) invalidates all reply
    // ownership. The composer drops every entry for this source.
    Q_EMIT sendsAbandoned();
}

bool KickChatSource::isEchoDuplicate(const QString &messageId) const
{
    if (messageId.isEmpty()) {
        return false;
    }
    // Rendered already? Then a redelivered frame is the same row. Resolved
    // send rows keep their local id in the model's ids_, so the wire-id scan
    // (not indexOfId) is the honest check. G-04-6: a row still waiting for the
    // model's ~16 ms flush is equally real, and missing it lets a send arm a
    // pending entry for a message the user can already see.
    if (model_->containsMessageId(messageId) || model_->containsQueuedMessageId(messageId)
        || model_->indexOfId(messageId) >= 0) {
        return true;
    }
    // Or buffered behind the in-flight backfill (the row is real, just not
    // inserted yet). Never insert a second copy of it later.
    for (const auto &row : pendingLiveRows_) {
        if (row->messageId().has_value() && *row->messageId() == messageId) {
            return true;
        }
    }
    return false;
}

void KickChatSource::setTokenProvider(std::function<QString()> provider)
{
    tokenProvider_ = std::move(provider);
    write_.setTokenProvider(tokenProvider_);
}

void KickChatSource::setRefreshHandler(
    std::function<void(std::function<void(bool)>)> handler)
{
    refreshHandler_ = std::move(handler);
}

QString KickChatSource::manualIdDevtoolsHint(const QString &slug) const
{
    // The exact D-11 locked spec line, built inside kick/ so no endpoint
    // string ever crosses the layer boundary (the isolation rule).
    return QStringLiteral(
               "In a browser: open kick.com/%1 → DevTools console (F12) → run "
               "fetch('/api/v2/channels/%1') → copy chatroom.id.")
        .arg(slug);
}

std::expected<void, RawFrameLog::Error> KickChatSource::enableFrameRecording(
    const QString &dirPath)
{
    return frameLog_.enable(dirPath.isEmpty() ? RawFrameLog::defaultDirectory() : dirPath);
}

bool KickChatSource::startRawFrameRecording()
{
    // The popover switch path: the typed error reverts the switch in QML
    // (enable() is re-enterable — an already-on recording is a no-op
    // success, D-18's rotation/purge boundaries unchanged).
    return enableFrameRecording().has_value();
}

void KickChatSource::stopRawFrameRecording()
{
    // The clean off: closes the file; write() no-ops until the next
    // enable (D-17 — zero chat-content bytes on disk while off).
    frameLog_.disable();
}

// ── The D-09 ladder ───────────────────────────────────────────────────────

void KickChatSource::startLookup(const QString &slug)
{
    if (slug.isEmpty()) {
        // Defensive: a missing slug is a notfound, never a network call
        // with a garbage URL (the KickRest guard mirrors this).
        failLookup(QStringLiteral("notfound"));
        return;
    }
    requestChannelLookup();
}

// The default I/O edge (the offline suite overrides with canned answers):
// the real lookup over QNAM, delivered through the session-guarded wrapper.
void KickChatSource::requestChannelLookup()
{
    const quint64 session = sessionId_;
    rest_.resolveChannel(slug_, [this, session](LookupResult result) {
        deliverLookupResult(std::move(result), session);
    });
}

void KickChatSource::deliverLookupResult(LookupResult result, quint64 requestSession)
{
    if (stopping_ || requestSession != sessionId_) {
        return; // superseded or torn down meanwhile
    }
    handleLookupResult(std::move(result));
}

void KickChatSource::handleLookupResult(LookupResult result)
{
    if (result.has_value()) {
        const ChannelIds &ids = result.value();
        channelId_ = ids.channel;
        chatroomId_ = ids.chatroom;
        // 261208-sub-badges: the SAME response authored this channel's real
        // subscriber art; every row built after this point uses it.
        subscriberBadges_ = ids.subscriberBadges;
        // 04-02: the broadcaster id a user send requires — this lookup is the
        // only source of it (three-ID rule; never a chatroom id).
        userId_ = ids.user;
        // A successful lookup ALWAYS refreshes the cache (D-09) — the
        // blocked fallback then reads the freshest mapping Whisper has.
        writeIdCache(slug_, ids);
        // 04-04: the channel-role document is requested once per session
        // (it needs the slug AND a bearer). Failure keeps the gate fail-open.
        fetchChannelRole();
        // 05-02 (D5-05): the open-time snapshot from the SAME lookup response
        // is applied BEFORE bring-up, so the strip is already truthful when the
        // first socket command goes out — and an offline snapshot still
        // connects like any other channel. viewers -1 only when the snapshot
        // carries no count, so Plan 01's absent-count merge contract applies.
        if (ids.status.has_value() && ids.status->known) {
            setStatus(true, ids.status->live,
                      ids.status->viewerCountKnown ? ids.status->viewerCount : -1,
                      ids.status->streamTitle);
        } else {
            // No parseable snapshot (wire drift): status stays UNKNOWN — never
            // fabricated from the ids or inherited from a previous channel.
            resetStatusState();
        }
        beginBringup();
        return;
    }

    const LookupError &error = result.error();
    switch (error.reason) {
    case FailureReason::NotFound:
        failLookup(QStringLiteral("notfound"));
        return;
    case FailureReason::Blocked: {
        // D-09's zero-dependency degraded mode: the id cache is consulted
        // FIRST — previously-opened channels keep working when Cloudflare
        // says no. Only a cache miss shows the blocked panel.
        if (const auto cached = readIdCache(slug_)) {
            qWarning().noquote() << "kick: lookup blocked; using cached ids for" << slug_;
            // 05-02 (D5-05, A05-DEGRADED-STATUS): the cache carries ids only —
            // there is no open-time snapshot on this rung. Status returns to
            // UNKNOWN here (never the previous channel's) and is driven only by
            // a real channel-feed publication after the subscribe lands.
            resetStatusState();
            channelId_ = cached->channel;
            chatroomId_ = cached->chatroom;
            subscriberBadges_ = cached->subscriberBadges;
            beginBringup();
            return;
        }
        failLookup(QStringLiteral("blocked"));
        return;
    }
    case FailureReason::Connect:
        failLookup(QStringLiteral("connect"));
        return;
    }
}

void KickChatSource::writeIdCache(const QString &slug, const ChannelIds &ids)
{
    if (slug.isEmpty()) {
        return;
    }
    QSettings settings;
    settings.setValue(QStringLiteral("kick/idCache/%1/channel").arg(slug),
                      ids.channel.value);
    settings.setValue(QStringLiteral("kick/idCache/%1/chatroom").arg(slug),
                      ids.chatroom.value);
    // 261208-sub-badges: the badge ladder rides the same cached lookup, so a
    // Cloudflare-blocked reopen still shows the channel's authored sub art.
    if (!ids.subscriberBadges.isEmpty()) {
        settings.setValue(QStringLiteral("kick/idCache/%1/subBadges").arg(slug),
                          subscriberBadgesToJson(ids.subscriberBadges));
    } else {
        settings.remove(QStringLiteral("kick/idCache/%1/subBadges").arg(slug));
    }
}

std::optional<ChannelIds> KickChatSource::readIdCache(const QString &slug) const
{
    if (slug.isEmpty()) {
        return std::nullopt;
    }
    const QSettings settings;
    const QVariant channel =
        settings.value(QStringLiteral("kick/idCache/%1/channel").arg(slug));
    const QVariant chatroom =
        settings.value(QStringLiteral("kick/idCache/%1/chatroom").arg(slug));
    if (!channel.isValid() || !chatroom.isValid()) {
        return std::nullopt;
    }
    ChannelIds ids;
    ids.channel = ChannelId{channel.toLongLong()};
    ids.chatroom = ChatroomId{chatroom.toLongLong()};
    if (ids.channel.value <= 0 || ids.chatroom.value <= 0) {
        return std::nullopt; // a garbage entry is a miss, never a bad open
    }
    // The realtime read path never needs the user id — it is deliberately
    // not cached (no third field to go stale).
    ids.user = UserId{0};
    ids.subscriberBadges = subscriberBadgesFromJson(
        settings.value(QStringLiteral("kick/idCache/%1/subBadges").arg(slug))
            .toString());
    return ids;
}

// ── Bring-up: descriptor → JWT → validated open → connect → subscribe ────

void KickChatSource::beginBringup()
{
    if (stopping_) {
        return;
    }
    markerSeen_ = false;
    teardownTransport(); // a fresh transport per attempt (fresh command ids)
    requestConnectionDescriptor();
}

// The default I/O edge: Pattern 2 — the URL is always negotiated:
// channel-scoped descriptor when the lookup produced a channel id, the
// channelless general descriptor on the manual-ID rung. Never hardcoded.
void KickChatSource::requestConnectionDescriptor()
{
    const quint64 session = sessionId_;
    auto onDescriptor = [this, session](DescriptorResult result) {
        deliverDescriptorResult(std::move(result), session);
    };
    if (channelId_.value != 0) {
        rest_.requestDescriptor(channelId_, clientUuid_, std::move(onDescriptor));
    } else {
        rest_.requestGeneralDescriptor(clientUuid_, std::move(onDescriptor));
    }
}

void KickChatSource::deliverDescriptorResult(DescriptorResult result,
                                             quint64 requestSession)
{
    if (stopping_ || requestSession != sessionId_) {
        return; // superseded or torn down meanwhile
    }
    handleDescriptorResult(std::move(result));
}

void KickChatSource::handleDescriptorResult(DescriptorResult result)
{
    if (!result.has_value()) {
        handleBringupFailure(QStringLiteral("descriptor failed: ")
                             + result.error().detail);
        return;
    }
    const DescriptorInfo &info = result.value();
    if (info.provider != QStringLiteral("centrifugo")) {
        // A Pusher-shaped answer parses with an empty wssUrl — offered but
        // unsupported this phase, recorded honestly, never a crash
        // (Pattern 2: the October revocation proof flows both ways).
        qWarning().noquote() << "kick: descriptor offered unsupported provider:"
                             << info.provider;
        handleBringupFailure(QStringLiteral("unsupported provider offered"));
        return;
    }
    // The transport re-checks validateWssUrl at its own point of use
    // (T-01-08); the source checks it here to decide BEFORE creating the
    // transport — defense at both ends of the same untrusted answer.
    if (!validateWssUrl(info.wssUrl)) {
        handleBringupFailure(QStringLiteral("descriptor wss url rejected"));
        return;
    }
    validatedUrl_ = info.wssUrl;
    requestGuestJwt(false);
}

// The default I/O edge: the real guest JWT over QNAM. The SAME edge serves
// plan 04's refresh flow (isRefresh=true) — same endpoint, same uuid, the
// caller routes the result by flow.
void KickChatSource::requestGuestJwt(bool isRefresh)
{
    const quint64 session = sessionId_;
    rest_.requestGuestJwt(clientUuid_, [this, session, isRefresh](AuthResult authResult) {
        deliverGuestJwtResult(std::move(authResult), isRefresh, session);
    });
}

void KickChatSource::deliverGuestJwtResult(AuthResult result, bool isRefresh,
                                           quint64 requestSession)
{
    if (stopping_ || requestSession != sessionId_) {
        return; // superseded or torn down meanwhile
    }
    handleAuthResult(std::move(result), isRefresh);
}

void KickChatSource::handleAuthResult(AuthResult result, bool isRefresh)
{
    if (isRefresh) {
        // The refresh flow: the old token is about to expire and a fresh
        // one just arrived for the SAME uuid — send it as the refresh
        // frame. On failure the session degrades to a FULL reconnect
        // (fresh JWT + resubscribe), never a limping half-dead session
        // riding a stale token (T-01-15). The old transport is NOT torn
        // down on that path — it can run inside the transport's own
        // refreshDue emission; the scheduled retry's beginBringup()
        // destroys it off the emission stack (Pitfall 6).
        if (!result.has_value()) {
            qWarning().noquote() << "kick: refresh auth failed ("
                                 << result.error().detail
                                 << ") — degrading to a full reconnect";
            jwt_.clear(); // the stale token never survives the failure
            if (state() == ChatSource::State::Connected) {
                dropStartedMs_ = QDateTime::currentMSecsSinceEpoch();
                setState(ChatSource::State::Reconnecting);
            }
            scheduleReconnect();
            return;
        }
        jwt_ = result.value();
        if (transport_ != nullptr) {
            transport_->refresh(jwt_);
        }
        return;
    }
    if (!result.has_value()) {
        handleBringupFailure(QStringLiteral("guest auth failed: ")
                             + result.error().detail);
        return;
    }
    openTransport(validatedUrl_, result.value());
}

// The transport factory edge: production builds the real Centrifugo socket
// transport; the offline lifecycle suite overrides this to script a
// MockTransport. The ttl override (the --lifecycle-smoke-only seam) rides
// along either way.
std::unique_ptr<ws::CentrifugoTransport> KickChatSource::createTransport()
{
    auto transport = std::make_unique<ws::CentrifugoTransport>(&frameLog_);
    if (ttlOverrideSeconds_ > 0) {
        transport->setTtlOverrideSeconds(ttlOverrideSeconds_);
    }
    return transport;
}

void KickChatSource::openTransport(const QUrl &validatedUrl, const QString &jwt)
{
    jwt_ = jwt;
    transport_ = createTransport();
    transport_->setConnectionId(clientUuid_.toString(QUuid::WithoutBraces));

    QObject::connect(transport_.get(), &ws::CentrifugoTransport::connected, this, [this] {
        if (stopping_) {
            return;
        }
        // Socket-level open only — the connect command follows; the
        // CONNECTED marker is still the .v2 subscribe reply ahead (A4).
        transport_->sendConnect(jwt_);
    });
    QObject::connect(transport_.get(), &ws::CentrifugoTransport::negotiated, this,
                     [this](qint64 ttlSeconds, qint64 pingSeconds) {
        if (stopping_) {
            return;
        }
        // The reply's facts, recorded as integers the moment they arrive;
        // the transport has already armed its timers from the same two
        // numbers (refresh at ttl − margin, watchdog at ping × 1.5).
        connectTtlSeconds_ = ttlSeconds;
        connectPingSeconds_ = pingSeconds;
        qWarning().noquote() << "kick: negotiated ttl=" << ttlSeconds
                             << "s ping=" << pingSeconds << "s";

        // Subscribe ALL FIVE feeds (the planner's Open Question 4
        // resolution): chat renders; the other four are logged-only,
        // seeding Phase 2's parser corpus from day one. The .v2 feed goes
        // FIRST so its reply — the connected marker — is unambiguous.
        const QString chatroom = QString::number(chatroomId_.value);
        v2SubscribeId_ = transport_->subscribe(
            QStringLiteral("chatrooms.%1.v2").arg(chatroom));
        transport_->subscribe(QStringLiteral("chatrooms.%1").arg(chatroom));
        transport_->subscribe(QStringLiteral("chatroom_%1").arg(chatroom));
        if (channelId_.value != 0) {
            const QString channel = QString::number(channelId_.value);
            transport_->subscribe(QStringLiteral("channel.%1").arg(channel));
            transport_->subscribe(QStringLiteral("channel_%1").arg(channel));
        }
    });
    QObject::connect(transport_.get(), &ws::CentrifugoTransport::refreshDue, this,
                     [this] {
        if (stopping_) {
            return;
        }
        // The refresh timer fired (armed at ttl − margin from the reply):
        // a FRESH guest JWT for the SAME client uuid, then the refresh
        // frame. Failure routes to the reconnect policy — never a zombie
        // half-dead session (T-01-15).
        requestGuestJwt(true);
    });
    QObject::connect(transport_.get(), &ws::CentrifugoTransport::refreshed, this,
                     [this](qint64 replyTtlSeconds) {
        if (stopping_) {
            return;
        }
        Q_UNUSED(replyTtlSeconds); // the transport re-armed itself from it
        Q_EMIT sessionRefreshed();
    });
    QObject::connect(transport_.get(), &ws::CentrifugoTransport::frameReceived, this,
                     [this](const QString &line) {
        if (stopping_) {
            return;
        }
        handleLine(line);
    });
    QObject::connect(transport_.get(), &ws::CentrifugoTransport::closed, this,
                     [this](int closeCode, const QString &reason) {
        if (stopping_) {
            return;
        }
        qWarning().noquote() << "kick: transport closed, code =" << closeCode
                             << "reason =" << reason;

        // Plan-04 policy: the CODE picks the path, never a stringly
        // guess. Terminal bands discard identity and climb the minutes-
        // scale ladder; everything else reconnects with backoff.
        if (classifyCloseCode(closeCode) == ClosePolicy::Terminal) {
            applyTerminalPolicy(closeCode, reason);
            return;
        }
        if (closeCode < 3000 || closeCode >= 5000) {
            // A5: no Kick close code has ever been observed — unknown or
            // unset codes retry WITH the raw code in the log line above,
            // the evidence the corpus needs when Kick sends something new.
            qWarning().noquote() << "kick: unknown close code — defaulting to"
                                    " backoff reconnect (A5)";
        }
        if (state() == ChatSource::State::Connected) {
            // Live coverage lost: start the gap clock and climb the
            // backoff ladder (the sustained-loss policy runs off the
            // same clock inside scheduleReconnect).
            dropStartedMs_ = QDateTime::currentMSecsSinceEpoch();
            setState(ChatSource::State::Reconnecting);
            scheduleReconnect();
        } else if (retryLoopActive()) {
            // A reconnect attempt died — the ladder continues (Offline
            // included: past the sustained boundary the honest chip stays
            // Offline while attempts keep coming).
            scheduleReconnect();
        } else if (state() == ChatSource::State::Connecting) {
            // The initial attempt never reached the marker: the plain
            // "Couldn't open" variant; Enter retries.
            handleBringupFailure(QStringLiteral("transport closed before connect"));
        }
        // Idle: we closed it ourselves — nothing to do.
    });
    QObject::connect(transport_.get(), &ws::CentrifugoTransport::errorOccurred, this,
                     [this](const QString &detail) {
        if (stopping_) {
            return;
        }
        // closed() is the single reconnect trigger for an established
        // socket (it always follows); the pre-open refusals (rejected
        // descriptor URL, refused handshake) never produce closed(), so
        // Connecting handles its own failure here.
        qWarning().noquote() << "kick: transport error:" << detail;
        if (state() == ChatSource::State::Connecting) {
            handleBringupFailure(QStringLiteral("transport error before connect"));
        }
    });

    transport_->open(validatedUrl);
}

void KickChatSource::teardownTransport()
{
    if (!transport_) {
        return;
    }
    // Detach, close NOW, destroy LATER. This runs from inside the
    // transport's own signal dispatch (closed/errorOccurred mid-emission
    // — the primary offline failure mode: DNS/TLS refused fires
    // errorOccurred while Connecting → handleBringupFailure → here). A
    // synchronous reset() would free the transport — and with it the
    // QWebSocket whose member-function frame is still live on the call
    // stack — while Qt's emission machinery keeps iterating it: the
    // documented delete-sender-from-slot UB. Signals detach first (no
    // re-entry into the source, and the socket's own close-side signals
    // land nowhere), close() stops the timers and closes the socket NOW
    // (the lifetime rule kept — a new transport created immediately
    // afterward cannot observe this one), and deleteLater() defers
    // destruction off any emission stack.
    auto *t = transport_.release();
    QObject::disconnect(t, nullptr, this, nullptr);
    t->close();
    t->deleteLater();
    jwt_.clear(); // the token never outlives the connection object (V3/V7)
}

void KickChatSource::handleBringupFailure(const QString &detail)
{
    qWarning().noquote() << "kick:" << detail;
    if (retryLoopActive()) {
        // A retry attempt failed — climb the ladder; the gap clock keeps
        // running from the FIRST drop (live coverage is still lost, and
        // Offline is one of the retrying states — the chip never lies
        // about a background attempt in flight).
        scheduleReconnect();
        return;
    }
    teardownTransport();
    setState(ChatSource::State::Idle);
    Q_EMIT lookupFailed(QStringLiteral("connect"));
}

void KickChatSource::failLookup(const QString &reason)
{
    teardownTransport();
    setState(ChatSource::State::Idle);
    Q_EMIT lookupFailed(reason);
}

void KickChatSource::scheduleReconnect()
{
    // D-16 bookkeeping first: every retry-loop event re-examines the outage
    // clock — past the sustained threshold the chip goes Offline (once)
    // with the one honest row, while attempts keep coming underneath.
    maybeDeclareSustainedOffline();

    // The never-give-up proof: every closed/failed event that reaches the
    // retry loop counts as a reconnect demand, even when a pending attempt
    // coalesces the actual timer (double-close races — socket drop plus a
    // late watchdog — must not double-schedule or inflate the ladder).
    ++reconnectAttemptsScheduled_;
    if (reconnectPending_) {
        return; // one in-flight attempt: coalesce onto its timer
    }
    reconnectPending_ = true;

    // Jitter at the consumption site (ExponentialBackoff stays pure): a
    // ±20% draw around the rung so a mass-disconnect wave of Whisper
    // clients never thunder-herds Kick's gateway.
    const int jitterPercent = QRandomGenerator::global()->bounded(
                                  2 * kBackoffJitterPercent + 1)
        - kBackoffJitterPercent;
    const qint64 delayMs =
        applyPercentJitter(backoff_.next().count(), jitterPercent);
    const quint64 session = sessionId_;
    QTimer::singleShot(static_cast<int>(delayMs), this, [this, session] {
        if (stopping_ || session != sessionId_) {
            return; // superseded or stopped during the wait
        }
        reconnectPending_ = false; // the slot is free for the next failure
        if (!retryLoopActive()) {
            return; // success landed meanwhile — the demand is stale
        }
        beginBringup();
    });
}

void KickChatSource::applyTerminalPolicy(int closeCode, const QString &reason)
{
    Q_UNUSED(reason); // already on the closed log line with the raw code
    // A terminal code is Kick REFUSING this identity: discard it (fresh
    // uuid, stale JWT), climb the minutes-scale ladder, and schedule one
    // coalesced bring-up. The raw code rides the log for the corpus (A5).
    clientUuid_ = QUuid::createUuid();
    jwt_.clear();
    terminalLadder_.noteTerminal();
    qWarning().noquote() << "kick: terminal close code" << closeCode
                         << "— fresh identity, ladder rung"
                         << terminalLadder_.consecutive();

    // The refusal landed before the connected marker — a failed BRING-UP,
    // not a coverage drop, so the failure panel owns it (Enter retries).
    // The identity/ladder bookkeeping above is kept — Kick refused this
    // identity — while the retry bookkeeping below is skipped: a path
    // that schedules no timer must never inflate
    // reconnectAttemptsScheduled_ nor leave reconnectPending_ set (a
    // stale pending flag would coalesce future genuine reconnects onto a
    // dead timer).
    if (state() == ChatSource::State::Connecting) {
        handleBringupFailure(QStringLiteral("terminal close before connect"));
        return;
    }

    ++reconnectAttemptsScheduled_;
    if (reconnectPending_) {
        return; // the ladder climbed; the pending timer carries the attempt
    }
    reconnectPending_ = true;
    if (state() == ChatSource::State::Connected) {
        // Dropped from live coverage: the gap clock starts here and the
        // chip goes honest while the (long) terminal wait runs.
        dropStartedMs_ = QDateTime::currentMSecsSinceEpoch();
        setState(ChatSource::State::Reconnecting);
    }
    const int jitterPercent = QRandomGenerator::global()->bounded(
        kTerminalJitterPercent + 1); // [0, +25%]: the refused spread out
    const qint64 delayMs = TerminalLadder::delayMsFor(
        terminalLadder_.consecutive() - 1, jitterPercent);
    const quint64 session = sessionId_;
    QTimer::singleShot(static_cast<int>(delayMs), this, [this, session] {
        if (stopping_ || session != sessionId_) {
            return; // superseded: a newer session owns its own flag/timer
        }
        reconnectPending_ = false;
        if (!retryLoopActive()) {
            return;
        }
        beginBringup();
    });
}

void KickChatSource::maybeDeclareSustainedOffline()
{
    if (!retryLoopActive()) {
        return; // no outage in flight (bring-up failures have no gap clock)
    }
    if (dropStartedMs_ <= 0 || sustainedRowsInserted_ > 0) {
        return; // no clock running, or the row already landed (exactly once)
    }
    const qint64 elapsedMs = QDateTime::currentMSecsSinceEpoch() - dropStartedMs_;
    if (elapsedMs < sustainedOfflineThresholdMs_) {
        return; // still inside the honest-Reconnecting window
    }
    // D-16: the outage outlasted the threshold — ONE distinct system row
    // (mock-parity copy) and the honest Offline chip; retries keep coming
    // underneath, the row never repeats, the chip never flaps.
    qWarning().noquote() << "kick: connection lost for" << elapsedMs
                         << "ms — declaring sustained offline (retries continue)";
    appendRow(Message::system(QString::fromUtf16(
        u"Connection lost — Whisper keeps retrying in the background. Chat "
        u"resumes automatically when Kick answers.")));
    setState(ChatSource::State::Offline);
    sustainedRowsInserted_ = 1;
}

bool KickChatSource::retryLoopActive() const
{
    // Offline is a RETRYING state: past the sustained boundary the chip is
    // honest about coverage while the loop keeps running underneath —
    // scheduling from Offline (not only Reconnecting) is what keeps the
    // app from dying the morning-death (Pitfall 3).
    const auto currentState = state();
    return currentState == ChatSource::State::Reconnecting
        || currentState == ChatSource::State::Offline;
}

// ── History backfill (02-03, RESEARCH Pattern 3) ────────────────────────────

// The default I/O edge: one page over the same QNAM seam every REST call
// rides, delivered through the session-guarded wrapper (T-02-14: a late
// answer after open()/close()/stop() dies at the wrapper, never reaches
// the rows). rest_.close() in open()/close() aborts the in-flight reply
// without firing its completion — the supersede rides for free.
void KickChatSource::requestHistory()
{
    const quint64 session = sessionId_;
    rest_.fetchHistory(channelId_, [this, session](HistoryResult result) {
        deliverHistoryResult(std::move(result), session);
    });
}

void KickChatSource::deliverHistoryResult(HistoryResult result, quint64 requestSession)
{
    if (stopping_ || requestSession != sessionId_) {
        return; // superseded or torn down meanwhile
    }
    handleHistoryResult(std::move(result));
}

void KickChatSource::appendOrBufferLive(std::shared_ptr<const Message> row)
{
    // A late frame for an id already deleted in this session is dropped before
    // either publication path. Exact wire identity only; wire-less rows are
    // unaffected and empty ids never match the ledger.
    if (row && row->messageId().has_value()
        && serverDeleteObserved(*row->messageId())) {
        return;
    }
    if (backfillPending_) {
        // Drop the oldest when the buffer is full so a slow/stalled backfill
        // cannot retain unbounded rows (the newest are the ones still live).
        if (pendingLiveRows_.size() >= kMaxPendingLiveRows) {
            pendingLiveRows_.erase(pendingLiveRows_.begin());
        }
        pendingLiveRows_.push_back(std::move(row));
        return;
    }
    appendRow(std::move(row));
}

int KickChatSource::flushPendingLiveRows()
{
    int flushed = 0;
    for (auto &row : pendingLiveRows_) {
        if (row->messageId().has_value()
            && serverDeleteObserved(*row->messageId())) {
            continue;
        }
        appendRow(std::move(row));
        ++flushed;
    }
    pendingLiveRows_.clear();
    return flushed;
}

// ── Reply resolution (02-04, RESEARCH Pattern 6) ────────────────────────────

Message::ReplyContext KickChatSource::resolveReply(const QString &parentId,
                                                   const QString &fallbackAuthor,
                                                   const QString &fallbackSnippet,
                                                   const QVector<Message::Segment> &fallbackSegments) const
{
    Message::ReplyContext reply;
    // 05-04 (D5-10): the immutable parent id rides on EVERY resolution path —
    // ring hit, in-band fallback, and dual miss alike — before either return.
    // A reply to one of the signed-in user's own confirmed sends therefore
    // mentions even when the parent author is unavailable.
    reply.id = parentId;
    if (!parentId.isEmpty()) {
        if (const auto parent = channel_->lookup(parentId)) {
            // Cache hit: the parent's OWN author, floored color, and text
            // — the ring is authoritative (Pattern 6). The color was
            // floored when the parent row was built, so a hit reuses it
            // verbatim (T-02-18): no floor is ever recomputed here or in
            // any delegate.
            reply.author = parent->author();
            reply.snippet = elidedSnippet(parent->displayText());
            // 261208-reply-emotes: the ring's own parsed runs drive the header,
            // so a cached parent's emotes render exactly as they did in chat.
            reply.segments = parent->segments();
            reply.color = parent->identityColor();
            return reply;
        }
    }
    // Miss (or no parent id): the in-band copy — complete and muted. The
    // color stays INVALID, QML's one-bit fallback signal (color.valid);
    // both renderings are whole, never half-rendered. Empty fallback
    // (the dual miss) leaves all three empty and the delegate hides the
    // header entirely.
    reply.author = fallbackAuthor;
    reply.snippet = elidedSnippet(fallbackSnippet);
    reply.segments = fallbackSegments;
    return reply;
}

void KickChatSource::handleHistoryResult(HistoryResult result)
{
    // The flag clears FIRST: everything below is the normal live path
    // again (one page per open, D2-11 — this never re-arms).
    backfillPending_ = false;

    if (!result.has_value()) {
        // D2-12: a failed backfill NEVER fails the open — buffered live
        // rows flush, and the quiet hint lands only when nothing else
        // has. Status/detail in the log, never payload bytes (T-02-12).
        qWarning().noquote() << "kick: history backfill failed ("
                             << result.error().detail
                             << ") — degrading to live-only";
        flushPendingLiveRows();
        enqueueQuietHintIfEmpty();
        return;
    }

    const HistoryPage &page = result.value();

    // 02-03 Task 2 (CONN-04): the page's pin — or its absence — projects
    // onto the banner state WITH the page, so a channel with a pin shows
    // it from the moment the join resolves, never waiting for a live pin
    // event. The tracer's parse already normalized the payload; this
    // path only consumes the struct. An absent or malformed page pin
    // leaves the banner absent (open() already cleared any stale state).
    if (page.pin.has_value()) {
        setPinned(page.pin->author, page.pin->text);
    } else {
        clearPinned();
    }

    // Dedupe by messageId (Pattern 3 step 4): a row that streamed in live
    // during the fetch AND sits in the page is represented by its
    // history copy — the buffered duplicate drops in the flush below.
    QSet<QString> pageIds;
    for (const HistoryMessage &row : page.rows) {
        if (row.messageId.has_value() && !serverDeleteObserved(*row.messageId)) {
            pageIds.insert(*row.messageId);
        }
    }

    // History rows first, ascending (the parser sorted them), each with
    // its own SERVER minute mark and History provenance — never the
    // constructor clock (the RESEARCH anti-pattern), never a counted row
    // (D2-05: flushPending filters Provenance::Live). Reply resolution
    // is the SAME dual-source path as the live arm (02-04 Task 2): rows
    // append one at a time, so a parent EARLIER in this page is already
    // indexed when its reply is built — and a live reply answering a
    // history row hits the same index after the flush below. 02-06:
    // badges and segments ride along — parser-built data for Phase 3,
    // the same contract the live rows carry.
    for (const HistoryMessage &row : page.rows) {
        // The page may have been in flight when either delete path confirmed
        // this exact id. Filter before row construction and before pageIds can
        // influence buffered-live dedupe.
        if (row.messageId.has_value() && serverDeleteObserved(*row.messageId)) {
            continue;
        }
        const QColor identity = row.rawIdentityColor.isValid()
            ? row.rawIdentityColor
            : defaultIdentityColor();
        QVector<Message::Badge> badges = row.badges;
        applySubscriberBadgeArt(badges, subscriberBadges_);
        appendRow(Message::history(row.author,
                                   ThemeController::floorIdentityColor(identity),
                                   row.displayText, row.createdAt, row.messageId,
                                   resolveReply(row.replyParentId, row.replyAuthor,
                                                row.replySnippet, row.replySegments),
                                   std::move(badges), row.segments, row.senderUserId));
    }

    // Then the buffered live rows, minus the duplicates the page already
    // carries.
    for (auto it = pendingLiveRows_.begin(); it != pendingLiveRows_.end();) {
        const std::optional<QString> &id = (*it)->messageId();
        if (id.has_value()
            && (serverDeleteObserved(*id) || pageIds.contains(*id))) {
            it = pendingLiveRows_.erase(it);
            continue;
        }
        ++it;
    }
    flushPendingLiveRows();

    // The resolved-empty join (a valid empty channel — messages:[] with
    // cursor:null is a SUCCESS, RESEARCH §5): the quiet hint through the
    // one shared seam, identical copy, cleared by the first arriving row
    // (D2-12: a join is never a blank screen).
    enqueueQuietHintIfEmpty();
}

// ── Live frames ───────────────────────────────────────────────────────────

void KickChatSource::handleLine(const QString &line)
{
    // Every realtime line is untrusted, user-influenced input (T-01-11):
    // lenient parse, skip-never-crash, and nothing here can reach disk
    // except through the transport's RawFrameLog sink (already redacted).
    const auto doc = QJsonDocument::fromJson(line.toUtf8());
    if (!doc.isObject()) {
        return;
    }
    const QJsonObject object = doc.object();

    if (object.contains(QStringLiteral("push"))) {
        // 02-02: classify FIRST — the publication's kind resolves before
        // any row construction, so the duplicate host shape (StreamHosted,
        // the non-v2 feed) can never build a second raid row (T-02-08).
        // ONE dispatch site handles every event kind; the parser stays the
        // only place raw QJson is read, the source builds rows.
        const auto kind = classifyPublication(line.toUtf8());
        switch (kind) {
        case PayloadKind::Sub:
        case PayloadKind::GiftedSub:
        case PayloadKind::Host: {
            if (const auto fields = parseEvent(line.toUtf8())) {
                if (const auto copy = eventCopy(kind, *fields)) {
                    // Events carry no identity color on the wire; the muted
                    // default keeps the role contract (the delegate colors
                    // the actor by CATEGORY, never identity). During a
                    // pending backfill these buffer WITH chat rows so a
                    // raid that already happened can never land above the
                    // older page rows (02-03, Pattern 3's chronology
                    // contract).
                    appendOrBufferLive(Message::event(
                        std::move(copy->actor),
                        ThemeController::floorIdentityColor(defaultIdentityColor()),
                        std::move(copy->text), eventKindFor(kind)));
                }
                // An empty gift list: the copy-level drop — no row, no log
                // (the row never existed, nothing was skipped mid-flight).
            }
            return;
        }
        case PayloadKind::Hosted:
            // The non-v2 duplicate raid: a KNOWN shape, dropped before any
            // row construction — a name-only note, never payload bytes
            // (T-02-08, T-02-09).
            qWarning() << "kick: dropping duplicate host event (StreamHostedEvent)";
            return;
        case PayloadKind::ChatMessage:
        case PayloadKind::None:
            break;  // the Phase 1 chat path owns these (and logs the skips)
        }

        // 02-03 Task 2: pin events classify as None (the row classifier
        // deliberately knows only row names), so they are claimed HERE by
        // name — banner state, never a row (Pattern 4): they project onto
        // the pinned properties, never touch the row flow, and never bump
        // unread. A malformed Created clears to absent — never a broken
        // strip; a Deleted ignores its data entirely (it may be an empty
        // array, RESEARCH trap #2).
        if (kind == PayloadKind::None) {
            // 05-01 (STAT-01/STAT-02): the channel status events, claimed by
            // name FIRST in this block. The recorded feed carries them on
            // channel.{id} (already subscribed); they are state, never rows.
            // An absent viewer_count passes -1 — the seam preserves any
            // existing snapshot count and never fabricates one.
            if (const auto status = parseStatusEvent(line.toUtf8())) {
                setStatus(true, status->live, status->viewers.value_or(-1),
                          status->title);
                return;
            }

            if (const auto pinEvent = parsePinPublication(line.toUtf8())) {
                if (pinEvent->kind == PinEventKind::Deleted) {
                    clearPinned();
                } else if (pinEvent->pin.has_value()) {
                    setPinned(std::move(pinEvent->pin->author),
                              std::move(pinEvent->pin->text));
                } else {
                    // Malformed pin payload: the banner ends up ABSENT
                    // (the UI-SPEC error row), never a broken strip.
                    // Name-only log — pin content is chat content
                    // (T-02-12).
                    qWarning() << "kick: malformed pin event — banner absent";
                    clearPinned();
                }
                return;
            }

            // 04-04 (MODR-01): the two moderation events, claimed by name in
            // this SAME block and BEFORE any chat parse — one dispatch site
            // for every PayloadKind::None publication (RESEARCH Pattern 8).
            // Each returns after handling: neither is a chat row.
            if (const auto deleted = parseMessageDeletedEvent(line.toUtf8())) {
                // WebSocket and HTTP delete success share this exact-id path:
                // remember the observation, remove rendered/queued copies, and
                // purge any backfill-buffered copy before it can publish.
                applyServerDelete(deleted->messageId, true);
                return;
            }
            if (const auto banned = parseUserBannedEvent(line.toUtf8())) {
                // ONE system row per ban event — never a chat row, never an
                // optimistic row from our own verb click. expires_at is
                // absolute and rendered as a local time by the copy builder.
                appendRow(Message::system(buildBanNotice(*banned)));
                return;
            }
        }

        // Publications are parsed AT THE BOUNDARY — the double-encoded
        // data, the field-shape leniency, the skip log discipline all live
        // in KickMessageParser; the source builds rows, nothing more.
        if (const auto fields = parseChatMessage(line.toUtf8())) {
            const QColor identity = fields->rawIdentityColor.isValid()
                ? fields->rawIdentityColor
                : defaultIdentityColor();
            // 261208-sub-badges: swap the bundled subscriber placeholder for
            // this channel's authored tier art before the immutable row exists.
            QVector<Message::Badge> badges = fields->badges;
            applySubscriberBadgeArt(badges, subscriberBadges_);
            // The luminance floor applies WHERE THE MESSAGE IS BUILT —
            // delegates stay dumb (mock parity, T-01-04). The wire id
            // rides along (02-03) and the reply context resolves HERE
            // (02-04, Pattern 6): the owning tab's ring first, the
            // in-band copy second, empty third — the delegate only
            // renders the immutable result. 02-06: badges and segments
            // ride along too — parser-built data for Phase 3, never
            // re-parsed anywhere else.
            //
            // Built BEFORE the correlation check so the SAME immutable row
            // either resolves a pending send (in place) or appends normally —
            // the resolved row is byte-identical to a non-pending insert.
            auto row = Message::chat(
                std::move(fields->author),
                ThemeController::floorIdentityColor(identity),
                std::move(fields->displayText), Provenance::Live,
                fields->messageId,
                resolveReply(fields->replyParentId, fields->replyAuthor,
                             fields->replySnippet, fields->replySegments),
                std::move(badges), std::move(fields->segments),
                fields->senderUserId);

            // 05-04 (D5-10): an echo authored by the signed-in user is a
            // CONFIRMED own send. Its wire id stays eligible as a mention
            // parent for the whole session (no cap, no eviction), so a reply
            // to it alerts even after the row scrolls out of the ring. The
            // set is cleared only at open/teardown, never by a reconnect or
            // an identity change.
            if (fields->messageId.has_value() && !fields->messageId->isEmpty()
                && fields->senderUserId.has_value() && selfUserId_ > 0
                && *fields->senderUserId == selfUserId_) {
                model_->rememberOwnMessageId(*fields->messageId);
            }

            // 04-02/04-05 (SEND-02): the echo correlation, checked BEFORE
            // any insert. A frame whose id is a pending send resolves that
            // send's row in place — NEVER a second row. A frame whose id is
            // already represented is a redelivery and is dropped, so
            // exactly one row ever exists per wire id.
            if (fields->messageId.has_value() && !fields->messageId->isEmpty()) {
                const auto pending = pendingSends_.find(*fields->messageId);
                if (pending != pendingSends_.end()) {
                    const QString localId = pending->localId;
                    const QString requestId = pending->requestId;
                    pendingSends_.erase(pending);
                    if (pendingSends_.isEmpty()) {
                        sendExpiryTimer_.stop();
                    }
                    // The echo IS the confirmation: flip the pending row to
                    // normal. If the row is gone (dropped by a timeout race
                    // or a cap trim) do NOT insert one — the send was
                    // already settled; report success so the composer clears.
                    if (model_->resolvePending(localId, row)) {
                        // The ring indexes confirmed chat rows for later
                        // replies — the resolved row must be replyable.
                        channel_->append(row);
                    }
                    endSend();
                    Q_EMIT sendEchoConfirmed(requestId);
                    Q_EMIT sendSucceeded(requestId);
                    return;
                }
                // G-04-4: this send had already expired out of pendingSends_
                // (15 s without an echo at a connected socket), so the composer
                // was told "unconfirmed" and handed its body back. The echo
                // proves it landed after all — insert the authoritative row
                // unless a copy is already represented (a cap trim, a manual
                // resend with this id), and tell the composer to retract the
                // text it restored. Checked BEFORE the duplicate drop: even when
                // a row for this id exists, the restored text must be taken
                // back.
                if (const auto late = expiredSends_.find(*fields->messageId);
                    late != expiredSends_.end()) {
                    const QString body = late->text;
                    expiredSends_.erase(late);
                    if (!isEchoDuplicate(*fields->messageId)) {
                        appendOrBufferLive(std::move(row));
                    }
                    Q_EMIT sendConfirmedLate(body);
                    return;
                }
                if (isEchoDuplicate(*fields->messageId)) {
                    return;
                }
            }
            appendOrBufferLive(std::move(row));
        }
        return;
    }

    if (!markerSeen_ && object.contains(QStringLiteral("subscribe"))) {
        // The connected marker (assumption A4): the chatrooms.{id}.v2
        // subscribe reply — never the socket open. Only its exact command
        // id flips the state; every other feed's ack is just an ack.
        if (const auto replyId = readInt(object, "id");
            replyId.has_value() && *replyId == v2SubscribeId_) {
            markerSeen_ = true;
            if (dropStartedMs_ > 0) {
                // Reconnect success: the honest gap row with the REAL
                // drop duration (D-14) — the reason the clock started at
                // the first drop, not at each failed retry.
                emitGapDetected(QDateTime::currentMSecsSinceEpoch() - dropStartedMs_);
                dropStartedMs_ = 0;
            }
            backoff_.reset();   // success resets the ladder
            terminalLadder_.noteSuccess(); // …and the terminal rungs
            sustainedRowsInserted_ = 0;     // a future outage is a NEW outage
            // 02-03 (Pattern 3): the FIRST marker of a slug-path open
            // backfills one page before the hint decision — Connected
            // flips WITHOUT the hint (the deferred seam, Pitfall P-4's
            // flash) and live rows buffer behind the fetch so chronology
            // can never invert (Pitfall P-3). A reconnect's marker skips
            // the fetch — the ring already holds this open's rows, and
            // re-appending the newest 25 would duplicate them — and the
            // manual-ID rung has no channel id at all; both fall through
            // to the Phase 1 connect behavior: Connected plus the quiet
            // hint when nothing is rendered.
            if (!historyRequested_ && channelId_.value > 0) {
                historyRequested_ = true;
                backfillPending_ = true;
                markConnectedDeferred();
                requestHistory();
            } else {
                markConnected();
            }
        }
        return;
    }

    if (!markerSeen_ && object.contains(QStringLiteral("error"))) {
        // WR-06: a Centrifugo ERROR reply to the .v2 subscribe — the
        // marker can never arrive after a refusal (bad chatroom id after
        // an API change, an auth policy shift), and the socket stays open
        // with the server heartbeating, so neither closed() nor the
        // watchdog ever fires. Route to the existing failure policy
        // instead of parking the UI on "Connecting" forever. Only the
        // .v2 feed's own command id counts; the other feeds' refusals
        // stay corpus-only. This runs inside the transport's
        // frameReceived emission — safe because teardownTransport()
        // destroys deferred (deleteLater), never synchronously.
        if (const auto replyId = readInt(object, "id");
            v2SubscribeId_ > 0 && replyId.has_value() && *replyId == v2SubscribeId_) {
            const QJsonObject error = object.value(QStringLiteral("error")).toObject();
            handleBringupFailure(QStringLiteral("subscribe error reply (code ")
                                 + QString::number(readInt(error, "code").value_or(0))
                                 + QStringLiteral(")"));
        }
        return;
    }

    // Everything else — connect replies (handled by the transport),
    // unsub pushes — is corpus-only this plan.
}

void KickChatSource::assertGuiThread() const
{
    // Single-threaded realtime is the hot-reload-safe architecture
    // (Pitfall 6); cross-thread misuse becomes an instant debug assert.
    Q_ASSERT(QThread::currentThread() == QCoreApplication::instance()->thread());
}

} // namespace whisper::kick
