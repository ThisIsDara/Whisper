#pragma once

#include "chat/ChatSource.h"
#include "util/ExponentialBackoff.h"

#include <QTimer>

namespace whisper {

// Scenario-driven mock implementing the ChatSource seam. Every state
// transition flows through stateChanged exactly like the real source will.
class MockChatSource : public ChatSource
{
    Q_OBJECT
public:
    explicit MockChatSource(QObject *parent = nullptr);

    void open(const OpenRequest &request) override;
    void close() override;
    // 04-02: a simulated echo — the row appears through the same seam a real
    // echo would drive, with no second insert path. rate-limited / forbidden
    // scenarios fail instead.
    void sendMessage(const QString &text, const QString &replyToId = {}) override;

    // 04-04: the card's read requests, answered offline so both branches are
    // view-testable — a positive id resolves a profile and a follow age; a
    // zero id answers unavailable.
    void requestUserProfile(qint64 userId) override;
    void requestFollowAge(qint64 userId, const QString &username) override;

    // 04-04: the moderation verbs, answered offline so the card's actions and
    // failure copy are testable without a network. "mod-forbidden" makes
    // every verb answer moderationFailed("forbidden").
    void deleteMessage(const QString &messageId) override;
    void banUser(qint64 userId, int durationMinutes, const QString &reason) override;
    void unbanUser(qint64 userId) override;

    // "steady" | "gap" | "sustained" | "fail-lookup" | "quiet" | "events"
    // | "history" | "backfill-fail" | "rate-limited" | "forbidden"
    // | "mod-forbidden" | "restore-partial-failure"
    void setScenario(const QString &scenario);

    // 05-21 (POLH-02): the ONE slug the offline tab-restore diagnostic makes
    // fail. Only "restore-partial-failure" consults it, and only that exact
    // normalized request slug fails — every other valid slug still connects,
    // so partial restore is proven instead of a blanket offline mode.
    void setFailureSlug(const QString &slug);
    // The reason this source actually emitted through lookupFailed, or an
    // empty string. Cleared at each open/close, so a transcript can never
    // claim a failure this row's source did not perform.
    QString lookupFailureReason() const { return lookupFailureReason_; }

private:
    void beginLive();       // Connected + scenario machinery
    void onStreamTick();
    void scheduleEventRows(); // events: the three timed event rows
    void onDropped();       // Reconnecting (gap) / sustained-loss buildup
    void onResumed();       // gap: gap row + Connected + stream restart
    void onSustainedLoss(); // sustained row + Offline + retries
    void onRetryTick();     // backoff-shaped retry while Offline
    void stopTimers();
    // Connecting → Idle + lookupFailed(reason) after ConnectDelayMs, unless
    // superseded meanwhile.
    void failAfterDelay(const QString &reason);
    // 02-03 Task 3: the join scripts. history mirrors the kick source's
    // deferred connect (no hint mid-fetch, Pitfall P-4), then lands a
    // scripted page — ascending History rows with SERVER minute marks plus
    // a pin — and continues live below it. backfill-fail scripts the
    // degraded join: the fetch fails, the quiet hint lands through the
    // shared seam, and the first live row afterwards clears it.
    void beginHistoryJoin();
    void onHistoryPage();
    void beginBackfillFailJoin();

    QString scenario_ = QStringLiteral("steady");
    QTimer connectTimer_;  // Connecting → scenario resolution
    QTimer streamTimer_;   // message stream
    QTimer dropTimer_;     // live → drop
    QTimer resumeTimer_;   // gap: reconnect window
    QTimer lossTimer_;     // Reconnecting → sustained loss
    QTimer retryTimer_;    // Offline: retry ticks
    ExponentialBackoff backoff_;
    int messageIndex_ = 0;
    // fail-lookup rehearsal: slug ladder blocked → connect → live (a new
    // slug restarts the ladder); manual chatroom-ID rejected once, then
    // accepted.
    int slugAttempts_ = 0;
    int manualIdAttempts_ = 0;
    QString ladderSlug_;
    // 05-21: the configured partial-restore failure slug (normalized) and the
    // reason this source actually emitted, if any.
    QString failureSlug_;
    QString lookupFailureReason_;
};

} // namespace whisper
