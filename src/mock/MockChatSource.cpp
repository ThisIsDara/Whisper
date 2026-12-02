#include "mock/MockChatSource.h"

#include "ui/ThemeController.h"

#include <QColor>
#include <QDateTime>
#include <QString>
#include <QtGlobal>

namespace whisper {

namespace {

// Time-compressed scenario constants (the real 5-minute sustained-loss
// constant belongs to plan 04).
constexpr int ConnectDelayMs = 400;
constexpr int StreamIntervalMs = 300;
constexpr int GapStreamMs = 3000;
constexpr int GapReconnectMs = 8000;
constexpr int SustainedStreamMs = 1500;
constexpr int SustainedLossDelayMs = 2000;
// 02-03 join windows (compressed from kHistoryTimeoutMs's 4s real shape):
// the scripted fetch the marker defers behind, and the hint's dwell in the
// degraded join before live rows replace it.
constexpr int HistoryFetchMs = 700;
constexpr int BackfillFailMs = 900;
constexpr int HintDwellMs = 1300;

struct AuthorProfile
{
    const char16_t *name;
    const char *hex;
};

// Rotating authors + identity colors. The very dark and very light entries
// make the luminance floor visibly exercised (per the scenario contract).
// Identity palette: deliberate cool blues/ambers — never the functional cyan
// accent (Theme.accent), which is reserved for state and actions.
const AuthorProfile kAuthors[] = {
    {u"NightOwl45", "#6EA8FE"},
    {u"streamer_main", "#1F6FEB"},
    {u"darklord", "#0A0A0A"},
    {u"kaicat", "#E8A33D"},
    {u"Lumen", "#F5F5F5"},
    {u"mod_bot", "#7E7E89"},
};
constexpr int kAuthorCount = (int)(sizeof(kAuthors) / sizeof(kAuthors[0]));

const QString kLines[] = {
    QStringLiteral("first message in the mock stream"),
    QStringLiteral("gg"),
    QStringLiteral("no way that just happened"),
    QStringLiteral("how do you get the emote to work"),
    QStringLiteral("LETS GOOO"),
    QStringLiteral("the dark username is readable, the floor works"),
    QStringLiteral("chat is this real"),
    QStringLiteral("pog"),
    QStringLiteral("this client is so smooth"),
    QStringLiteral("who is clipping today"),
};
constexpr int kLineCount = (int)(sizeof(kLines) / sizeof(kLines[0]));

} // namespace

MockChatSource::MockChatSource(QObject *parent)
    : ChatSource(parent)
{
    connectTimer_.setSingleShot(true);
    connect(&connectTimer_, &QTimer::timeout, this, [this] { beginLive(); });

    streamTimer_.setInterval(StreamIntervalMs);
    connect(&streamTimer_, &QTimer::timeout, this, &MockChatSource::onStreamTick);

    dropTimer_.setSingleShot(true);
    connect(&dropTimer_, &QTimer::timeout, this, &MockChatSource::onDropped);

    resumeTimer_.setSingleShot(true);
    connect(&resumeTimer_, &QTimer::timeout, this, &MockChatSource::onResumed);

    lossTimer_.setSingleShot(true);
    connect(&lossTimer_, &QTimer::timeout, this, &MockChatSource::onSustainedLoss);

    retryTimer_.setSingleShot(true);
    connect(&retryTimer_, &QTimer::timeout, this, &MockChatSource::onRetryTick);
}

void MockChatSource::setScenario(const QString &scenario)
{
    if (scenario == QStringLiteral("steady") || scenario == QStringLiteral("gap")
        || scenario == QStringLiteral("sustained") || scenario == QStringLiteral("quiet")
        || scenario == QStringLiteral("events")) {
        scenario_ = scenario;
    } else if (scenario == QStringLiteral("fail-lookup")) {
        scenario_ = scenario;
    } else if (scenario == QStringLiteral("history")
               || scenario == QStringLiteral("backfill-fail")) {
        scenario_ = scenario; // the 02-03 join scripts
    } else if (scenario == QStringLiteral("rate-limited")
               || scenario == QStringLiteral("forbidden")
               || scenario == QStringLiteral("mod-forbidden")) {
        scenario_ = scenario; // 04-02 send-failure / 04-04 moderation rehearsals
    } else if (scenario == QStringLiteral("restore-partial-failure")) {
        scenario_ = scenario; // 05-21 selective lookup failure
    } else {
        qWarning() << "Unknown mock scenario" << scenario << "- defaulting to steady";
        scenario_ = QStringLiteral("steady");
    }
}

void MockChatSource::setFailureSlug(const QString &slug)
{
    failureSlug_ = slug.trimmed().toLower();
}

void MockChatSource::open(const OpenRequest &request)
{
    // open() supersedes any in-flight attempt: stop everything, fresh rows.
    stopTimers();
    resetSendState();
    Q_EMIT sendsAbandoned();
    model_->clear();
    channel_->clear();
    backoff_.reset();
    setState(State::Connecting);
    // 05-21: a fresh open owns a fresh failure record — a transcript can only
    // ever report what THIS attempt actually emitted.
    lookupFailureReason_.clear();

    if (scenario_ == QStringLiteral("restore-partial-failure")) {
        // Selective offline failure: only the configured valid slug fails its
        // scripted lookup ("notfound"); every other slug follows the steady
        // connect path. No network, no global offline flag.
        const QString normalized = request.slug.trimmed().toLower();
        if (!request.chatroomId && !failureSlug_.isEmpty() && normalized == failureSlug_) {
            failAfterDelay(QStringLiteral("notfound"));
        } else {
            connectTimer_.start(ConnectDelayMs);
        }
        return;
    }

    if (scenario_ == QStringLiteral("fail-lookup")) {
        if (request.chatroomId) {
            // Degraded-lookup rehearsal, manual-ID path: the first ID
            // attempt is rejected once (lookupFailed("connect") drives the
            // inline field error); the retry is accepted.
            ++manualIdAttempts_;
            if (manualIdAttempts_ == 1) {
                failAfterDelay(QStringLiteral("connect"));
            } else {
                connectTimer_.start(ConnectDelayMs);
            }
            return;
        }
        // Slug ladder, stage per attempt: blocked → connect → live. A new
        // slug restarts the ladder; "Try again" on the same slug advances
        // it, exactly like the real degraded path will.
        if (request.slug != ladderSlug_) {
            ladderSlug_ = request.slug;
            slugAttempts_ = 0;
        }
        ++slugAttempts_;
        if (slugAttempts_ == 1) {
            failAfterDelay(QStringLiteral("blocked"));
        } else if (slugAttempts_ == 2) {
            failAfterDelay(QStringLiteral("connect"));
        } else {
            connectTimer_.start(ConnectDelayMs);
        }
        return;
    }

    connectTimer_.start(ConnectDelayMs);
}

void MockChatSource::failAfterDelay(const QString &reason)
{
    connectTimer_.stop();
    QTimer::singleShot(ConnectDelayMs, this, [this, reason] {
        if (state() != State::Connecting) {
            return; // superseded meanwhile
        }
        lookupFailureReason_ = reason;
        setState(State::Idle);
        Q_EMIT lookupFailed(reason);
    });
}

void MockChatSource::close()
{
    stopTimers();
    resetSendState();
    Q_EMIT sendsAbandoned();
    model_->clear();
    channel_->clear();
    lookupFailureReason_.clear();
    setState(State::Idle);
}

void MockChatSource::sendMessage(const QString &text, const QString &replyToId)
{
    Q_UNUSED(replyToId);
    if (state() != State::Connected || text.trimmed().isEmpty()) {
        return;
    }
    const QString requestId = beginSendRequest();
    if (scenario_ == QStringLiteral("rate-limited")) {
        Q_EMIT sendFailed(requestId, QStringLiteral("rate-limited"), text);
        return;
    }
    if (scenario_ == QStringLiteral("forbidden")) {
        Q_EMIT sendFailed(requestId, QStringLiteral("forbidden"), text);
        return;
    }
    // No-cooldown ruling (2026-11-24): concurrent sends are supported; the
    // simulated echo settles each one independently.
    beginSend();
    // The simulated echo: the row lands through the ordinary append seam after
    // one event-loop turn, exactly like a real echo arriving on the socket.
    QTimer::singleShot(0, this, [this, text, requestId] {
        appendRow(Message::chat(QString::fromUtf16(u"you"),
                                ThemeController::floorIdentityColor(
                                    QColor(QLatin1String("#6EA8FE"))),
                                text));
        endSend();
        Q_EMIT sendEchoConfirmed(requestId);
        Q_EMIT sendSucceeded(requestId);
    });
}

void MockChatSource::requestUserProfile(qint64 userId)
{
    if (userId <= 0) {
        QTimer::singleShot(0, this, [this, userId] {
            Q_EMIT userProfileFailed(userId, QStringLiteral("notfound"));
        });
        return;
    }
    QTimer::singleShot(0, this, [this, userId] {
        Q_EMIT userProfileReady(userId, QStringLiteral("MockUser"), QString());
    });
}

void MockChatSource::requestFollowAge(qint64 userId, const QString &username)
{
    // The username is the real route's path segment; offline there is nothing
    // to look up, so it is accepted and ignored.
    Q_UNUSED(username);
    if (userId <= 0) {
        QTimer::singleShot(0, this, [this, userId] {
            Q_EMIT followAgeUnavailable(userId);
        });
        return;
    }
    QTimer::singleShot(0, this, [this, userId] {
        Q_EMIT followAgeReady(userId, QStringLiteral("Following since 2023-01-01"));
    });
}

namespace {

// One offline turn, then answer. Kept in the mock (never the seam) so the
// success/failure shapes stay readable per verb.
bool mockModForbidden(const QString &scenario)
{
    return scenario == QStringLiteral("mod-forbidden");
}

} // namespace

void MockChatSource::deleteMessage(const QString &messageId)
{
    const QString requestId = beginDeleteRequest(messageId);
    QTimer::singleShot(0, this, [this, requestId, messageId] {
        if (mockModForbidden(scenario_)) {
            Q_EMIT deleteMessageResolved(requestId, false,
                                         QStringLiteral("forbidden"));
            Q_EMIT moderationFailed(QStringLiteral("forbidden"));
            return;
        }
        const bool removed = model_->removeByIdEverywhere(messageId);
        Q_EMIT deleteMessageResolved(
            requestId, removed,
            removed ? QString() : QStringLiteral("invalid"));
        if (removed) {
            Q_EMIT moderationSucceeded(QStringLiteral("delete"));
        } else {
            Q_EMIT moderationFailed(QStringLiteral("invalid"));
        }
    });
}

void MockChatSource::banUser(qint64 userId, int durationMinutes, const QString &reason)
{
    Q_UNUSED(reason);
    const QString verb = durationMinutes > 0 ? QStringLiteral("timeout")
                                             : QStringLiteral("ban");
    const QString requestId = beginModerationRequest(userId, verb);
    QTimer::singleShot(0, this, [this, requestId, userId, verb] {
        if (mockModForbidden(scenario_)) {
            Q_EMIT moderationResolved(requestId, userId, verb, false,
                                      QStringLiteral("forbidden"));
            Q_EMIT moderationFailed(QStringLiteral("forbidden"));
            return;
        }
        // Event-driven confirmation, mock parity: the ban inserts ONE system
        // notice row (the feed's own record) — never a chat row.
        const QString name = QStringLiteral("MockUser");
        const QString notice = verb == QStringLiteral("timeout")
            ? name + QStringLiteral(" was timed out by a moderator")
            : name + QStringLiteral(" was banned by a moderator");
        Q_UNUSED(userId);
        appendRow(Message::system(notice));
        Q_EMIT moderationResolved(requestId, userId, verb, true, QString());
        Q_EMIT moderationSucceeded(verb);
    });
}

void MockChatSource::unbanUser(qint64 userId)
{
    const QString requestId =
        beginModerationRequest(userId, QStringLiteral("unban"));
    QTimer::singleShot(0, this, [this, requestId, userId] {
        if (mockModForbidden(scenario_)) {
            Q_EMIT moderationResolved(requestId, userId,
                                      QStringLiteral("unban"), false,
                                      QStringLiteral("forbidden"));
            Q_EMIT moderationFailed(QStringLiteral("forbidden"));
            return;
        }
        Q_EMIT moderationResolved(requestId, userId, QStringLiteral("unban"),
                                  true, QString());
        Q_EMIT moderationSucceeded(QStringLiteral("unban"));
    });
}

void MockChatSource::beginLive()
{
    // The 02-03 join scripts replace the Phase-1 connect shape: Connected
    // flips DEFERRED (no hint mid-fetch, Pitfall P-4), then the scripted
    // page (or its failure) lands on its own timer — the same visible
    // sequence the kick source runs against the real endpoint.
    if (scenario_ == QStringLiteral("history")) {
        beginHistoryJoin();
        return;
    }
    if (scenario_ == QStringLiteral("backfill-fail")) {
        beginBackfillFailJoin();
        return;
    }

    markConnected();

    if (scenario_ == QStringLiteral("quiet")) {
        return; // connected with zero messages — the hint row stays
    }
    if (scenario_ == QStringLiteral("events")) {
        // No chat stream — the three timed event rows ARE the scenario.
        scheduleEventRows();
        return;
    }

    streamTimer_.start();
    if (scenario_ == QStringLiteral("gap")) {
        dropTimer_.start(GapStreamMs);
    } else if (scenario_ == QStringLiteral("sustained")) {
        dropTimer_.start(SustainedStreamMs);
    }
}

// The events scenario (02-02 Task 3): one sub, one gifted-sub, one host
// row, staggered on timers well inside the 5s smoke window — the offline
// rendering proof for every event class. The copy text mirrors the D2-14
// builders verbatim (em dashes as u"" literals), the actors reuse the
// scenario's existing usernames so the smoke reads like the steady stream.
void MockChatSource::scheduleEventRows()
{
    // Event rows carry no identity color on the wire — parity with the real
    // source's floored muted default (KickChatSource::defaultIdentityColor).
    const QColor eventIdentity = ThemeController::floorIdentityColor(QColor(0x9A, 0x9A, 0xA2));

    QTimer::singleShot(600, this, [this, eventIdentity] {
        appendRow(Message::event(QString::fromUtf16(u"streamer_main"), eventIdentity,
                                 QString::fromUtf16(u"subscribed — 6 months"),
                                 EventKind::Sub));
    });
    QTimer::singleShot(1200, this, [this, eventIdentity] {
        appendRow(Message::event(QString::fromUtf16(u"kaicat"), eventIdentity,
                                 QString::fromUtf16(u"gifted a sub to Lumen"),
                                 EventKind::GiftedSub));
    });
    QTimer::singleShot(1800, this, [this, eventIdentity] {
        appendRow(Message::event(QString::fromUtf16(u"Lumen"), eventIdentity,
                                 QString::fromUtf16(u"raided with 42 viewers"),
                                 EventKind::Host));
    });
}

// ── The 02-03 join scripts ────────────────────────────────────────────
// Both mirror the kick source's visible sequence: the marker flips
// Connected WITHOUT the hint (the deferred seam), the fetch window plays
// out empty, then the outcome lands through the same seams the real
// source uses — so the smoke exercises the exact rows and banner the
// unit-tested paths produce.

void MockChatSource::beginHistoryJoin()
{
    // Connected, no hint, fetch in flight (Pitfall P-4: hint-now-then-
    // history is a visible flash on every open).
    markConnectedDeferred();
    QTimer::singleShot(HistoryFetchMs, this, [this] { onHistoryPage(); });
}

// The non-empty join: one scripted page — three ASCENDING history rows
// with SERVER minute marks (never the constructor clock), then the pin
// banner — and the live stream continuing below it.
void MockChatSource::onHistoryPage()
{
    if (state() != State::Connected) {
        return; // superseded meanwhile (close / new open)
    }
    const QDateTime base = QDateTime::currentDateTimeUtc();
    appendRow(Message::history(
        QString::fromUtf16(u"NightOwl45"),
        ThemeController::floorIdentityColor(QColor(QLatin1String("#6EA8FE"))),
        QString::fromUtf16(u"welcome back to the stream"),
        base.addSecs(-180), QStringLiteral("mock-hist-1")));
    appendRow(Message::history(
        QString::fromUtf16(u"streamer_main"),
        ThemeController::floorIdentityColor(QColor(QLatin1String("#1F6FEB"))),
        QString::fromUtf16(u"the pinned message explains tonight's rules"),
        base.addSecs(-90), QStringLiteral("mock-hist-2")));
    appendRow(Message::history(
        QString::fromUtf16(u"Lumen"),
        ThemeController::floorIdentityColor(QColor(QLatin1String("#F5F5F5"))),
        QString::fromUtf16(u"emotes render beautifully here"),
        base.addSecs(-30), QStringLiteral("mock-hist-3")));
    // The banner projects WITH the page (CONN-04) — the copy is the seam's
    // pre-built string, byte-identical to the kick fixture's pin.
    setPinned(QString::fromUtf16(u"alice"),
              QString::fromUtf16(u"hello pin content"));
    streamTimer_.start();
}

// The degraded join: the fetch fails, and the tab opens live-only with
// the quiet hint (D2-12 — never a blank screen, never an error panel).
// This quiet variant buffers nothing during the window, so the flush runs
// empty and the hint IS the first screen; the with-buffered-rows variant
// (flush, no hint) is pinned by failedBackfillFlushesLiveRowsOrDegrades-
// ToHint. The live stream starts after a dwell so the smoke shows the
// hint standing in, then the first arriving row clearing it.
void MockChatSource::beginBackfillFailJoin()
{
    markConnectedDeferred();
    QTimer::singleShot(BackfillFailMs, this, [this] {
        if (state() != State::Connected) {
            return; // superseded meanwhile
        }
        enqueueQuietHintIfEmpty();
        QTimer::singleShot(HintDwellMs, this, [this] {
            if (state() != State::Connected) {
                return;
            }
            streamTimer_.start();
        });
    });
}

void MockChatSource::onStreamTick()
{
    const auto &profile = kAuthors[messageIndex_ % kAuthorCount];
    // The luminance floor is applied where messages are BUILT — delegates
    // only ever receive pre-floored colors.
    appendRow(Message::chat(QString::fromUtf16(profile.name),
                            ThemeController::floorIdentityColor(QColor(QLatin1String(profile.hex))),
                            kLines[messageIndex_ % kLineCount]));
    ++messageIndex_;
}

void MockChatSource::onDropped()
{
    streamTimer_.stop();
    setState(State::Reconnecting);

    if (scenario_ == QStringLiteral("gap")) {
        resumeTimer_.start(GapReconnectMs);
    } else if (scenario_ == QStringLiteral("sustained")) {
        lossTimer_.start(SustainedLossDelayMs);
    }
}

void MockChatSource::onResumed()
{
    emitGapDetected(GapReconnectMs);
    markConnected();
    streamTimer_.start();
}

void MockChatSource::onSustainedLoss()
{
    appendRow(Message::system(QString::fromUtf16(
        u"Connection lost — Whisper keeps retrying in the background. Chat "
        u"resumes automatically when Kick answers.")));
    setState(State::Offline);
    onRetryTick();
}

void MockChatSource::onRetryTick()
{
    if (state() != State::Offline) {
        return;
    }
    retryTimer_.start((int)backoff_.next().count());
}

void MockChatSource::stopTimers()
{
    connectTimer_.stop();
    streamTimer_.stop();
    dropTimer_.stop();
    resumeTimer_.stop();
    lossTimer_.stop();
    retryTimer_.stop();
}

} // namespace whisper
