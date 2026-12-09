#pragma once

#include "chat/Channel.h"
#include "chat/ChatMessageModel.h"
#include "chat/Message.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QThread>
#include <QTimer>

#include <optional>

namespace whisper {

// Gap-row duration copy, humanized: "8s", "5m 32s", "1h 07m" — never raw
// seconds at or above 60. Pure; unit-tested in TestChatDomain. Lives here (the
// seam header) so the mock (this plan) and the real kick/ source (plan 03)
// format identical copy where reconnect rows are built.
inline QString humanizeDuration(qint64 ms)
{
    const qint64 totalSeconds = ms / 1000;
    if (totalSeconds < 60) {
        return QString::number(totalSeconds) + QStringLiteral("s");
    }
    const qint64 totalMinutes = totalSeconds / 60;
    if (totalMinutes < 60) {
        return QString::number(totalMinutes) + QStringLiteral("m ")
             + QString::number(totalSeconds % 60) + QStringLiteral("s");
    }
    return QString::number(totalMinutes / 60) + QStringLiteral("h ")
         + QString::number(totalMinutes % 60).rightJustified(2, u'0') + QStringLiteral("m");
}

// 05-01 (D5-08): the ONE viewer-count formatter. Pure, integer-only
// (quotient/remainder half-up — no multiplication can overflow), and the only
// place a viewer number becomes display copy (QML never formats a number).
//   < 0            -> ""            (unknown / no snapshot)
//   < 1000         -> "812"         (exact, no unit)
//   1000..9999     -> "4.2k"        (one decimal, half-up)
//   10000..999999  -> "12k"         (whole k, half-up)
//   1e6..9999999   -> "1.1M"        (one decimal, half-up)
//   otherwise      -> "12M"         (whole M, half-up)
// A one-decimal value that rounds up to ten promotes to the whole-unit form
// (9950 -> "10k"), so "10.0k" can never appear.
inline QString formatViewerCount(qint64 count)
{
    if (count < 0) {
        return {};
    }
    if (count < 1000) {
        return QString::number(count);
    }
    if (count < 10000) {
        const qint64 whole = count / 1000;
        const qint64 tenths = (count % 1000 + 50) / 100;
        if (whole + (tenths >= 10 ? 1 : 0) >= 10) {
            return QString::number((count + 500) / 1000) + QStringLiteral("k");
        }
        return QString::number(whole) + QLatin1Char('.')
             + QString::number(tenths) + QStringLiteral("k");
    }
    if (count < 1000000) {
        return QString::number((count + 500) / 1000) + QStringLiteral("k");
    }
    if (count < 10000000) {
        const qint64 whole = count / 1000000;
        const qint64 tenths = (count % 1000000 + 50000) / 100000;
        if (whole + (tenths >= 10 ? 1 : 0) >= 10) {
            return QString::number((count + 500000) / 1000000) + QStringLiteral("M");
        }
        return QString::number(whole) + QLatin1Char('.')
             + QString::number(tenths) + QStringLiteral("M");
    }
    // Overflow-safe half-up rounding: count can approach qint64 max here, so it
    // must never be widened by adding the half first (signed overflow = UB).
    const qint64 wholeMillions = count / 1000000;
    const qint64 halfRound = (count % 1000000 >= 500000) ? 1 : 0;
    return QString::number(wholeMillions + halfRound) + QStringLiteral("M");
}

// The slug-or-manual-ID union: the degraded-lookup ladder expressed in the
// seam itself. A slug open is the primary path; a manual chatroom ID open is
// the degraded fallback shown in the "blocked" failure-panel variant.
struct OpenRequest
{
    QString slug;
    std::optional<qint64> chatroomId;
};

// The seam both MockChatSource (this plan) and the real kick/ ChatSource
// (plans 02-04) implement. QML drives it via the registered source instance
// ("chatSource" context property); every signal is state-driven so the chip
// and overlays stay identical when the real source replaces the mock.
class ChatSource : public QObject
{
    Q_OBJECT
public:
    enum class State {
        Idle,
        Connecting,
        Connected,
        Reconnecting,
        Offline,
    };
    Q_ENUM(State)

    Q_PROPERTY(State state READ state NOTIFY stateChanged)
    Q_PROPERTY(ChatMessageModel *model READ model CONSTANT)
    // Pattern 4 (02-03 Task 2): the pinned banner is STATE on the source,
    // never a row — it never enters the row flow, never scrolls, and never
    // bumps the unread badge (a pin change is outside the locked
    // enumeration). pinnedText carries the PRE-BUILT display copy
    // ("Pinned by {username}: {content}", or "Pinned: {content}" without a
    // pinner) so mock and kick render byte-identical strips.
    Q_PROPERTY(bool hasPin READ hasPin NOTIFY pinnedChanged)
    Q_PROPERTY(QString pinnedAuthor READ pinnedAuthor NOTIFY pinnedChanged)
    Q_PROPERTY(QString pinnedText READ pinnedText NOTIFY pinnedChanged)
    // 04-02, amended 2026-11-24 (no-cooldown): the send lifecycle is OWNED BY
    // THE SEAM. Concrete sources call beginSend() per request and endSend() on
    // BOTH the success and the failure resolution, so it can never latch true
    // (T-04-12) — and because it is a COUNT, several sends may be in flight at
    // once without one settlement unlocking the others. The property is the
    // derived "any send outstanding" flag; nothing gates new sends on it.
    Q_PROPERTY(bool sendPending READ sendPending NOTIFY sendPendingChanged)
    // 04-04 (T-04-23): the moderation gate, tri-state through `known`. This
    // gate FAILS OPEN BY DESIGN: while the channel role is unknown (failed or
    // unrecognized `/me`) the affordances stay visible and only the server's
    // 403 is authoritative. A known non-moderator hides them (convenience
    // only). The residual risk — a non-moderator seeing buttons that can only
    // 403 — is recorded in the SUMMARY and UAT, not claimed as prevented.
    Q_PROPERTY(bool modPowersKnown READ modPowersKnown NOTIFY modPowersChanged)
    Q_PROPERTY(bool isModerator READ isModerator NOTIFY modPowersChanged)
    // 05-01 (D5-04/D5-07): per-tab channel status. UNKNOWN renders nothing
    // (statusKnown false, no strip, no reserved height); the first channel-feed
    // event decides. viewerCount is -1 when no count exists — the recorded feed
    // carries none, so the count is an open-time snapshot (Plan 02). The two
    // *Text properties are pre-formatted copy: QML never formats a number
    // (D5-08), and the exact integer rides separately for the tooltip.
    Q_PROPERTY(bool statusKnown READ statusKnown NOTIFY statusChanged)
    Q_PROPERTY(bool isLive READ isLive NOTIFY statusChanged)
    Q_PROPERTY(qint64 viewerCount READ viewerCount NOTIFY statusChanged)
    Q_PROPERTY(QString streamTitle READ streamTitle NOTIFY statusChanged)
    Q_PROPERTY(QString viewersCompact READ viewersCompact NOTIFY statusChanged)
    Q_PROPERTY(QString viewersExactText READ viewersExactText NOTIFY statusChanged)

    explicit ChatSource(QObject *parent = nullptr)
        : QObject(parent)
        , channel_(new Channel(this))
        , model_(new ChatMessageModel(this))
    {
        // 05-01 (D5-06): the coalescing window is measured on a MONOTONIC
        // clock, so a wall-clock jump/DST change can never widen or shrink it.
        viewerClock_.start();
    }

    ~ChatSource() override = default;

    State state() const
    {
        assertGuiThread();
        return state_;
    }

    ChatMessageModel *model() const
    {
        assertGuiThread();
        return model_;
    }

    // The pin banner state (Pattern 4). hasPin is the cheap visibility
    // gate; pinnedAuthor is the raw pinner ("" when the wire offered
    // none); pinnedText is the pre-built display copy — the exact
    // UI-SPEC Copywriting Contract strings.
    bool hasPin() const { return hasPin_; }
    QString pinnedAuthor() const { return pinnedAuthor_; }
    QString pinnedText() const { return pinnedText_; }

    bool sendPending() const { return pendingSendCount_ > 0; }

    bool modPowersKnown() const { return modPowersKnown_; }
    bool isModerator() const { return isModerator_; }

    // 05-01 status accessors (D5-04/D5-07/D5-08). The formatted strings are
    // built here from the one integer — the same "copy built once, identical
    // across mock and kick" precedent as pinnedText.
    bool statusKnown() const { return statusKnown_; }
    bool isLive() const { return isLive_; }
    qint64 viewerCount() const { return viewerCount_; }
    QString streamTitle() const { return streamTitle_; }
    QString viewersCompact() const { return formatViewerCount(viewerCount_); }
    QString viewersExactText() const
    {
        return viewerCount_ >= 0 ? QString::number(viewerCount_) : QString();
    }

    // 04-02 (SEND-02): submit a message on THIS source's channel. Pure, so a
    // forgotten override is a compile error, and so no concrete source can
    // silently inherit a second send path. replyToId is "" for a plain send.
    // A send while another is still in flight is ALLOWED (owner ruling,
    // 2026-11-24): there is no composer cooldown, and every send settles on
    // its own echo.
    Q_INVOKABLE virtual void sendMessage(const QString &text,
                                         const QString &replyToId = {}) = 0;

    // 04-04 (MODR-02): the card's two read requests. Pure virtuals so a
    // forgotten override is a compile error — every concrete source must
    // answer (the mock answers offline, the real one over the verified seam).
    // 04-16: the follow route is channel+name scoped, so the card passes the
    // row author's username as the path segment; userId stays the correlation
    // id the ready/unavailable signals carry.
    Q_INVOKABLE virtual void requestUserProfile(qint64 userId) = 0;
    Q_INVOKABLE virtual void requestFollowAge(qint64 userId,
                                              const QString &username) = 0;

    // 04-04 (MODR-01): the moderation verbs. Every concrete source must
    // answer (pure virtuals — a forgotten override is a compile error).
    // durationMinutes > 0 is a timeout; 0 is a permanent ban.
    Q_INVOKABLE virtual void deleteMessage(const QString &messageId) = 0;
    Q_INVOKABLE virtual void banUser(qint64 userId, int durationMinutes,
                                     const QString &reason) = 0;
    Q_INVOKABLE virtual void unbanUser(qint64 userId) = 0;

    // The open/close contract. `open` supersedes any in-flight attempt.
    virtual void open(const OpenRequest &request) = 0;
    Q_INVOKABLE virtual void close() = 0;

    // Terminal teardown (Pitfall 6): called from aboutToQuit BEFORE the
    // QSettings sync — the implementation must make its destruction safe
    // (abort in-flight I/O, close sockets, accept no further opens) and set
    // its stopping flag so its destructor can assert it. The default maps to
    // close(); the real kick source overrides with the full discipline.
    virtual void stop()
    {
        close();
    }

    // The blocked-panel devtools hint for manual chatroom-ID entry (D-11).
    // The COPY is owned by the concrete source's layer — the real kick
    // source builds the exact spec line from inside kick/, so no endpoint
    // string lives outside it (the standing isolation rule). Default: no
    // hint — the panel hides the row when the returned string is empty.
    Q_INVOKABLE virtual QString manualIdDevtoolsHint(const QString &slug) const
    {
        Q_UNUSED(slug);
        return {};
    }

    // D-17 raw-frame recording, driven from the debug popover's switch:
    // false = recording could NOT start (the caller reverts the switch
    // and shows the error copy — the raw-frames dir is never left in a
    // half-open state). The default (mock/dev sources) succeeds silently:
    // there is no protocol traffic to record behind dev tooling.
    Q_INVOKABLE virtual bool startRawFrameRecording() { return true; }
    Q_INVOKABLE virtual void stopRawFrameRecording() {}

    // QML cannot construct OpenRequest — these bridges build it.
    Q_INVOKABLE void openSlug(const QString &slug)
    {
        assertGuiThread();
        // 05-01 (D5-03): a fresh channel open starts with UNKNOWN status — a
        // reused source/tab must never inherit the previous channel's strip.
        resetStatusState();
        open(OpenRequest{slug, {}});
    }

    Q_INVOKABLE void openChatroomId(qint64 chatroomId)
    {
        assertGuiThread();
        resetStatusState();
        open(OpenRequest{QString(), chatroomId});
    }

    // 05-01 (D5-03/D5-05/D5-06/D5-07): the ONE status projection.
    //
    //  - `viewers < 0` means "no new count": a known-live update PRESERVES the
    //    existing snapshot count (an event without viewer_count must never
    //    erase it). `viewers >= 0` is a real replacement, including zero.
    //  - known/live/TITLE changes are authoritative and IMMEDIATE; they bypass
    //    the viewer gate entirely (a new stream must never be delayed).
    //  - a PURE viewer-only change coalesces to at most one count-bearing
    //    emission per `kViewerCoalesceMs` (1000ms): the first is immediate,
    //    later ones within the window are retained as the latest pending value
    //    and flushed by ONE single-shot timer at the window boundary.
    //  - known-offline or unknown clears count/title, cancels the timer, and
    //    DROPS any pending count so a stale value can never reappear.
    // Effective post-merge values are compared before emitting, so duplicate
    // publications are silent no-ops. Header-inline: ChatSource has no TU of
    // its own, and every target that compiles a concrete source already
    // includes this header.
    Q_INVOKABLE void setStatus(bool known, bool live, qint64 viewers,
                               const QString &title)
    {
        assertGuiThread();
        const bool newKnown = known;
        const bool newLive = known && live;

        // Offline / unknown: immediate authoritative clear, and any coalesced
        // viewer work still waiting is dropped.
        if (!newKnown || !newLive) {
            cancelViewerFlush();
            lastViewerEmitElapsedMs_ = -1;
            if (statusKnown_ == newKnown && isLive_ == false
                && viewerCount_ == -1 && streamTitle_.isEmpty()) {
                return;
            }
            statusKnown_ = newKnown;
            isLive_ = false;
            viewerCount_ = -1;
            streamTitle_.clear();
            Q_EMIT statusChanged();
            return;
        }

        // Known-live.
        const QString newTitle = title.isEmpty() ? streamTitle_ : title;
        const bool liveBecameTrue = !(statusKnown_ && isLive_);
        const bool titleChanged = newTitle != streamTitle_;
        const bool hasCount = viewers >= 0;

        // Authoritative, immediate: a live/title transition (and any count it
        // carries) never waits on the coalescer.
        if (liveBecameTrue || titleChanged) {
            const qint64 committed = hasCount ? viewers : viewerCount_;
            cancelViewerFlush();
            const bool countChanged = viewerCount_ != committed;
            const bool titleActuallyChanged = streamTitle_ != newTitle;
            statusKnown_ = true;
            isLive_ = true;
            viewerCount_ = committed;
            streamTitle_ = newTitle;
            if (hasCount) {
                lastViewerEmitElapsedMs_ = viewerClock_.elapsed();
            }
            if (liveBecameTrue || countChanged || titleActuallyChanged) {
                Q_EMIT statusChanged();
            }
            return;
        }

        // Pure known-live, same title. A countless event is NOT a viewer change
        // — it preserves the snapshot count and schedules nothing.
        if (!hasCount) {
            return;
        }
        if (!pendingViewer_.has_value() && viewers == viewerCount_) {
            return; // duplicate of the committed value with nothing queued
        }

        const qint64 now = viewerClock_.elapsed();
        const bool windowOpen = lastViewerEmitElapsedMs_ >= 0
            && (now - lastViewerEmitElapsedMs_) < kViewerCoalesceMs;
        if (windowOpen) {
            if (pendingViewer_.has_value() && *pendingViewer_ == viewers) {
                return; // the latest value is already queued
            }
            pendingViewer_ = viewers; // retain only the LATEST pending count
            const qint64 remaining =
                kViewerCoalesceMs - (now - lastViewerEmitElapsedMs_);
            QTimer *timer = viewerTimer();
            if (!timer->isActive()) {
                timer->start(static_cast<int>(remaining > 0 ? remaining : 0));
            }
            return;
        }

        // Window closed: emit the count now.
        cancelViewerFlush();
        if (viewers == viewerCount_) {
            return;
        }
        viewerCount_ = viewers;
        lastViewerEmitElapsedMs_ = now;
        Q_EMIT statusChanged();
    }

signals:
    void stateChanged(State newState);
    void gapDetected(qint64 durationMs);
    // Vocabulary: "notfound" | "blocked" | "connect" — drives the three
    // failure-panel variants.
    void lookupFailed(const QString &reason);
    // One signal for all three pinned properties (Pattern 4): the banner
    // re-binds as a unit, and a pin change never routes into the row
    // signals — unread is untouched by design.
    void pinnedChanged();

    // 05-01: one signal for all six status properties — the strip re-binds as
    // a unit and never creates a row or bumps unread (D5-07).
    void statusChanged();

    // 04-02 send lifecycle. reason vocabulary mirrors lookupFailed's string
    // discipline: "rate-limited" | "forbidden" | "unauthorized" | "invalid" |
    // "network" | "unconfirmed". QML owns the copy mapping; C++ never embeds
    // UI sentences outside kick/.
    //
    // `body` (2026-11-24 no-cooldown) is the exact text that failed, so the
    // composer can restore what was lost when several sends were in flight at
    // once. It is "" only when the seam never held a body (it always does in
    // practice).
    // 04-10 send lifecycle (CR-02). Every logical send owns one request id,
    // emitted synchronously at submission and preserved through refresh/retry,
    // echo, history verification, and final failure. `body` is the exact text
    // that failed so concurrent sends restore independently.
    void sendStarted(QString requestId);
    void sendSucceeded(QString requestId);
    void sendFailed(QString requestId, QString reason, QString body);
    // Echo authority is distinct from history-verification settlement.
    void sendEchoConfirmed(QString requestId);
    // Every source-session reset drops all outstanding reply ownership.
    void sendsAbandoned();
    // G-04-4: the echo for a send that had already expired into "unconfirmed"
    // finally arrived, so the message DID reach chat. `body` is the text the
    // composer was handed back on the failure; the composer retracts it if the
    // field still holds exactly that text.
    void sendConfirmedLate(const QString &body);
    void sendPendingChanged();

    // 04-04: the identity/follow-age answers the card binds. Vocabulary for
    // userProfileFailed: "notfound" | "unauthorized" | "network". The card
    // owns the copy; C++ never embeds a UI sentence here (the standing rule).
    void modPowersChanged();
    void userProfileReady(qint64 userId, QString name, QString avatarUrl);
    void userProfileFailed(qint64 userId, const QString &reason);
    void followAgeReady(qint64 userId, const QString &text);
    void followAgeUnavailable(qint64 userId);

    // 04-04 (MODR-01): the verb outcome. `verb` is "delete" | "timeout" |
    // "ban" | "unban"; `reason` is "forbidden" | "rate-limited" |
    // "unauthorized" | "invalid" | "network" | "unknown". The card owns the
    // copy; C++ never embeds a UI sentence here.
    // 04-07 (G-04-12): request-correlated delete lifecycle. The public verb
    // stays void; consumers settle delete ONLY from this result pair. `reason`
    // is empty on success and uses moderationFailed's vocabulary otherwise.
    void deleteMessageStarted(const QString &requestId, const QString &messageId);
    void deleteMessageResolved(const QString &requestId, bool removed,
                               const QString &reason);

    // CR-01: non-delete moderation is request-owned. The start signal is
    // synchronous and precedes any possibly synchronous completion; the result
    // carries the same request/target/verb and is emitted immediately before
    // the matching legacy signal. Delete keeps its dedicated pair above.
    void moderationStarted(QString requestId, qint64 userId, QString verb);
    void moderationResolved(QString requestId, qint64 userId, QString verb,
                            bool ok, QString reason);

    void moderationSucceeded(const QString &verb);
    void moderationFailed(const QString &reason);

protected:
    // --- shared plumbing for every source implementation -------------------

    void setState(State newState)
    {
        assertGuiThread();
        if (state_ == newState) {
            return;
        }
        state_ = newState;
        Q_EMIT stateChanged(newState);
    }

    // The seam owns the in-flight send count (2026-11-24, no-cooldown ruling):
    // concrete sources call beginSend() once per request and endSend() exactly
    // once on its resolution, so `sendPending` stays true while ANY send is
    // outstanding and never latches (T-04-12). A retry of the same logical send
    // (401 -> refresh -> resend) is NOT a second begin.
    void beginSend()
    {
        assertGuiThread();
        ++pendingSendCount_;
        if (pendingSendCount_ == 1) {
            Q_EMIT sendPendingChanged();
        }
    }

    void endSend()
    {
        assertGuiThread();
        if (pendingSendCount_ == 0) {
            return; // defensive: a settlement without a begin never underflows
        }
        --pendingSendCount_;
        if (pendingSendCount_ == 0) {
            Q_EMIT sendPendingChanged();
        }
    }

    // Terminal teardown only: the write seam was closed, so no resolution can
    // ever arrive for the outstanding sends. Reset to zero in one step.
    void resetSendState()
    {
        assertGuiThread();
        if (pendingSendCount_ == 0) {
            return;
        }
        pendingSendCount_ = 0;
        Q_EMIT sendPendingChanged();
    }

    // CR-02: mint a send request id before preflight or I/O. The synchronous
    // start signal lets the composer capture reply ownership before any
    // possibly synchronous failure can arrive.
    QString beginSendRequest()
    {
        assertGuiThread();
        const QString requestId =
            QStringLiteral("send-%1").arg(++sendRequestSequence_);
        Q_EMIT sendStarted(requestId);
        return requestId;
    }

    // 04-07: mint the correlation id before a source issues its delete request.
    // The start signal is synchronous, so the initiating UI owner is captured
    // before any (possibly synchronous scripted) completion can arrive.
    QString beginDeleteRequest(const QString &messageId)
    {
        assertGuiThread();
        const QString requestId =
            QStringLiteral("delete-%1").arg(++deleteRequestSequence_);
        Q_EMIT deleteMessageStarted(requestId, messageId);
        return requestId;
    }

    // CR-01: mint a non-delete request before preflight or I/O. Emitting the
    // start synchronously lets the view capture ownership before a scripted
    // (or otherwise synchronous) completion can arrive.
    QString beginModerationRequest(qint64 userId, const QString &verb)
    {
        assertGuiThread();
        const QString requestId =
            QStringLiteral("moderation-%1").arg(++moderationRequestSequence_);
        Q_EMIT moderationStarted(requestId, userId, verb);
        return requestId;
    }

    // 04-04: concrete sources land the role verdict here. Unknown stays
    // (false,false) — the fail-open default — and a positively known
    // non-moderator lands (true,false). No signal when unchanged.
    void setModPowers(bool known, bool isModerator)
    {
        assertGuiThread();
        if (modPowersKnown_ == known && isModerator_ == isModerator) {
            return;
        }
        modPowersKnown_ = known;
        isModerator_ = isModerator;
        Q_EMIT modPowersChanged();
    }

    // Message and System rows are history: channel ring + model. Hint rows are
    // transient UI and go to the model only.
    void appendRow(std::shared_ptr<const Message> row)
    {
        assertGuiThread();
        if (row->rowKind() != RowKind::Hint) {
            channel_->append(row);
        }
        model_->enqueue(std::move(row));
    }

    // Transition to Connected; inserts the quiet-channel hint when the model
    // is empty — counting rows still queued behind the ~16ms flush, so the
    // hint can never ride with an in-flight gap row (WR-04). The hint
    // disappears when the first chat message arrives.
    void markConnected()
    {
        setState(State::Connected);
        enqueueQuietHintIfEmpty();
    }

    // 02-03: Connected WITHOUT the hint — the deferred-connect seam the
    // backfill state machine calls at its marker, because the hint
    // decision must wait for the history fetch to resolve (Pitfall P-4:
    // hint-now-then-history is a visible flash on every open). Additive
    // and protected, mirroring markConnected's own shape; it never gains
    // a signal.
    void markConnectedDeferred()
    {
        setState(State::Connected);
    }

    // The quiet hint through the ONE seam every connect path shares:
    // markConnected defers here, and the backfill's resolved-empty and
    // degraded paths land the identical row under the identical
    // emptiness test (D2-12 — a join is never a blank screen).
    void enqueueQuietHintIfEmpty()
    {
        if (!model_->hasRenderedOrQueuedRows()) {
            model_->enqueue(Message::hint(
                QString::fromUtf16(u"Waiting for chat messages…")));
        }
    }

    // The pin projection seam (02-03 Task 2): concrete sources land EVERY
    // pin change here — the feed's Created event and the history page's
    // parsed pin alike — so the copy exists exactly once, pre-built,
    // identical across mock and kick. Empty content is NOT a pin: the
    // banner stays absent, never a broken strip (the malformed-payload
    // must-have). A pin change never touches unread (outside the locked
    // enumeration — D2-05).
    void setPinned(QString author, QString content)
    {
        if (content.isEmpty()) {
            clearPinned();
            return;
        }
        const QString copy = author.isEmpty()
            ? QStringLiteral("Pinned: ") + content
            : QStringLiteral("Pinned by ") + author
                  + QStringLiteral(": ") + content;
        if (hasPin_ && pinnedAuthor_ == author && pinnedText_ == copy) {
            return; // same pin re-announced — no signal, no banner churn
        }
        hasPin_ = true;
        pinnedAuthor_ = std::move(author);
        pinnedText_ = std::move(copy);
        Q_EMIT pinnedChanged();
    }

    void clearPinned()
    {
        if (!hasPin_) {
            return;
        }
        hasPin_ = false;
        pinnedAuthor_.clear();
        pinnedText_.clear();
        Q_EMIT pinnedChanged();
    }

    // 05-01 (D5-03): SESSION-OWNED status reset. Called before virtual open
    // (openSlug/openChatroomId) and from KickChatSource::close (therefore
    // stop()) so a new channel/pane can never inherit the previous channel's
    // strip. Resets every field, the one-shot viewer timer, the pending count,
    // and the coalescing window.
    void resetStatusState()
    {
        assertGuiThread();
        cancelViewerFlush();
        lastViewerEmitElapsedMs_ = -1;
        if (!statusKnown_ && !isLive_ && viewerCount_ == -1
            && streamTitle_.isEmpty()) {
            return; // already unknown — no spurious signal
        }
        statusKnown_ = false;
        isLive_ = false;
        viewerCount_ = -1;
        streamTitle_.clear();
        Q_EMIT statusChanged();
    }

    // Insert the reconnect system row and emit gapDetected — shared so mock
    // and real sources produce identical D-14 copy.
    void emitGapDetected(qint64 durationMs)
    {
        assertGuiThread();
        appendRow(Message::system(QString::fromUtf16(u"Reconnected — messages during the ")
                                  + humanizeDuration(durationMs)
                                  + QString::fromUtf16(u" gap were lost.")));
        Q_EMIT gapDetected(durationMs);
    }

    Channel *channel_ = nullptr;
    ChatMessageModel *model_ = nullptr;

private:
    void assertGuiThread() const
    {
        // Single-threaded QML is the hot-reload-safe architecture (Pitfall 6).
        Q_ASSERT(QThread::currentThread() == QCoreApplication::instance()->thread());
    }

    // ── 05-01 viewer-only coalescing (D5-06) ──────────────────────────────
    // At most one count-bearing emission per kViewerCoalesceMs; a SINGLE-SHOT
    // timer applies the latest retained value at the window boundary. It never
    // repeats and never performs I/O. lastViewerEmitElapsedMs_ is monotonic
    // (viewerClock_); -1 means no count-bearing emission this session.
    static constexpr qint64 kViewerCoalesceMs = 1000;

    QTimer *viewerTimer()
    {
        if (viewerFlushTimer_ == nullptr) {
            viewerFlushTimer_ = new QTimer(this);
            viewerFlushTimer_->setSingleShot(true);
            connect(viewerFlushTimer_, &QTimer::timeout, this,
                    [this] { flushPendingViewer(); });
        }
        return viewerFlushTimer_;
    }

    void cancelViewerFlush()
    {
        pendingViewer_.reset();
        if (viewerFlushTimer_ != nullptr && viewerFlushTimer_->isActive()) {
            viewerFlushTimer_->stop();
        }
    }

    void flushPendingViewer()
    {
        if (!pendingViewer_.has_value()) {
            return;
        }
        const qint64 value = *pendingViewer_;
        pendingViewer_.reset();
        lastViewerEmitElapsedMs_ = viewerClock_.elapsed();
        if (value == viewerCount_) {
            return; // the latest equals what is already shown — no signal
        }
        viewerCount_ = value;
        Q_EMIT statusChanged();
    }

    State state_ = State::Idle;
    int pendingSendCount_ = 0;
    quint64 sendRequestSequence_ = 0;
    quint64 deleteRequestSequence_ = 0;
    quint64 moderationRequestSequence_ = 0;

    // 04-04: the moderation gate (unknown by default — fail-open).
    bool modPowersKnown_ = false;
    bool isModerator_ = false;

    // Pin banner state (Pattern 4) — three properties, one signal.
    bool hasPin_ = false;
    QString pinnedAuthor_;
    QString pinnedText_;

    // 05-01 status state (D5-04/D5-07) — unknown until the first event or the
    // Plan-02 snapshot arrives. viewerCount_ is -1 when no count exists.
    bool statusKnown_ = false;
    bool isLive_ = false;
    qint64 viewerCount_ = -1;
    QString streamTitle_;

    // 05-01 viewer-only coalescing state (D5-06) — see the private helpers.
    QTimer *viewerFlushTimer_ = nullptr; // lazily created, single-shot
    QElapsedTimer viewerClock_;          // monotonic; started in the constructor
    qint64 lastViewerEmitElapsedMs_ = -1; // -1 = no count-bearing emission yet
    std::optional<qint64> pendingViewer_; // the latest count waiting for flush
};

} // namespace whisper
