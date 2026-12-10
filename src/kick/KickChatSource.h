#pragma once

// The real ChatSource (01-03 Task 2) — the mock-first payoff paying out:
// QML cannot tell it apart from MockChatSource. Owns the whole live read
// path inside kick/: the D-09 degraded-lookup ladder (manual ID → lookup
// → slug→id cache fallback), the descriptor→JWT→validated-open→connect→
// subscribe-five bring-up (Pattern 2 — the transport URL is always
// negotiated, never hardcoded), the A4 connected marker (the
// chatrooms.{id}.v2 subscribe reply, NEVER the socket open), the
// gap-row bookkeeping at every reconnect boundary, and the Pitfall-6
// stopping discipline (stop() from aboutToQuit, dtor asserts).
//
// The BasicPubSubManager adaptation: ONE managed connection (Centrifugo
// multiplexes all feeds), backoff reset on success, idempotent stop,
// supersede-by-session-id — chatterino's clients_ map dropped.

#include "chat/ChatSource.h"
#include "chat/MessageLimits.h"
#include "kick/KickHistoryParser.h"
#include "kick/KickRest.h"
#include "kick/KickTypes.h"
#include "kick/KickWrite.h"
#include "kick/RawFrameLog.h"
#include "util/ExponentialBackoff.h"

#include <QHash>
#include <QTimer>
#include <QUrl>
#include <QUuid>

#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace whisper::kick::ws {
class CentrifugoTransport;
} // namespace whisper::kick::ws

namespace whisper::kick {

// Subclassable (NOT final): the 01-04 offline lifecycle suite overrides the
// protected I/O seams (createTransport + the request/deliver pairs) to
// script canned answers and a MockTransport — the real policy, zero network.
class KickChatSource : public ChatSource
{
    Q_OBJECT
public:
    explicit KickChatSource(QObject *parent = nullptr);
    ~KickChatSource() override; // asserts stopping_ (the BasicPubSubManager rule)

    void open(const OpenRequest &request) override;
    void close() override;
    void stop() override;

    // 04-02 (SEND-02), amended 04-05: a send to THIS source's channel. The
    // broadcaster id is the one this source's own lookup produced (never a
    // chatroom id, never QML input). The preflight rejections below are
    // unchanged and NEVER create a row. A request that passes preflight
    // inserts ONE dimmed pending row synchronously; the echoed frame is still
    // the only authority that flips it to confirmed, and a failure/drop
    // removes it.
    void sendMessage(const QString &text, const QString &replyToId = {}) override;

    // 04-05: the signed-in identity the optimistic row is authored under.
    // The composition root re-applies this whenever AuthController's display
    // name or user id changes, so kick/ never includes auth/. Unknown
    // identity (signed out) leaves the author empty — never a fabricated
    // name.
    void setSelfIdentity(const QString &displayName, qint64 userId);

    // 04-04 (MODR-02): the user card's read requests. The profile goes over
    // the by-id document; follow age goes over the 04-16 proven channel-users
    // route (channel slug + the row author's username) and answers ready with
    // the server's date or unavailable — never a fabricated one.
    void requestUserProfile(qint64 userId) override;
    void requestFollowAge(qint64 userId, const QString &username) override;

    // 04-04 (MODR-01): the moderation verbs over the authenticated write seam.
    // No optimistic rows: a delete removes locally on success (the documented
    // exception), a ban/timeout/unban inserts NOTHING — the feed event is the
    // record. Unauthorized triggers exactly one refresh-then-retry.
    void deleteMessage(const QString &messageId) override;
    void banUser(qint64 userId, int durationMinutes, const QString &reason) override;
    void unbanUser(qint64 userId) override;

    // Composition-root wiring (04-02): the bearer read at request time, and
    // the one-shot refresh used on a 401. AuthController stays in auth/ — this
    // seam only sees plain callables.
    void setTokenProvider(std::function<QString()> provider);
    void setRefreshHandler(std::function<void(std::function<void(bool)>)> handler);

    // The D-11 devtools hint, built HERE so the kick.com/endpoint copy
    // never leaves the kick layer (the isolation rule; the deferred-item
    // resolution — relocation, not rewording).
    Q_INVOKABLE QString manualIdDevtoolsHint(const QString &slug) const override;

    // --live-smoke / --record opt-in (D-17): force-enable the redacted
    // raw-frame corpus for this session. Empty dirPath = the default
    // AppDataLocation/raw-frames home.
    std::expected<void, RawFrameLog::Error> enableFrameRecording(
        const QString &dirPath = QString());

    // 05-10 (POLH-02): flush this tab's two HTTP pools — the anonymous read
    // client and the authenticated write client — after a global proxy change.
    // Null-safe and idempotent at any lifecycle point (before open, after
    // close, after stop); clears only pooled keep-alive sockets, so cookies
    // and cached bodies survive. A lifecycle hook only: no proxy policy here.
    void clearConnectionCache()
    {
        rest_.clearConnectionCache();
        write_.clearConnectionCache();
    }

    // The debug popover's switch (01-04 Task 2): QML drives these through
    // the seam. The typed enable() error drives the switch revert; the
    // disable is the clean stop (file closed, zero further bytes).
    bool startRawFrameRecording() override;
    void stopRawFrameRecording() override;

    // ── Plan-04 lifecycle observability + dev seams ─────────────────────
    // Read-only policy state for the offline MockTransport suite (and the
    // --lifecycle-smoke harness); QML never binds these.
    [[nodiscard]] int reconnectAttemptsScheduled() const
    {
        return reconnectAttemptsScheduled_;
    }
    [[nodiscard]] int terminalLadderIndex() const { return terminalLadder_.consecutive(); }
    [[nodiscard]] int sustainedRowsInserted() const { return sustainedRowsInserted_; }
    // This session's client identity — terminal policy mints a fresh one.
    [[nodiscard]] QUuid clientUuid() const { return clientUuid_; }

    // Offline-suite injection: shrink the sustained-offline threshold so
    // the D-16 transition is provable without waiting the production
    // 5 minutes. Production reads kSustainedOfflineMs.
    void setSustainedOfflineThresholdMs(qint64 thresholdMs)
    {
        sustainedOfflineThresholdMs_ = thresholdMs > 0 ? thresholdMs : 0;
    }

    // Dev seam (--lifecycle-smoke): inject a short ttl the refresh timer
    // arms from for this session — proves the live refresh round-trip in
    // ~90 s instead of the 45-minute production ttl.
    void setRefreshTtlOverrideSeconds(qint64 ttlSeconds) { ttlOverrideSeconds_ = ttlSeconds; }

    // Offline send-verification seam: production uses 15 s of Connected time.
    // Zero is the deterministic immediate-expiry test value; no wall-clock
    // wait is needed to exercise the real sweep and verification policy.
    void setSendExpiryOverrideMs(qint64 thresholdMs)
    {
        sendExpiryMs_ = thresholdMs >= 0 ? thresholdMs : kSendExpiryMs;
    }
    void expireSendsForTest() { sweepPendingSends(); }

signals:
    // A refresh reply round-tripped (harness observability for
    // --lifecycle-smoke; QML never binds it).
    void sessionRefreshed();

protected:
    // ── The offline-suite seams ─────────────────────────────────────────
    // The I/O edges of the state machine as protected virtuals: the
    // MockTransport lifecycle suite overrides these to script canned
    // lookup/descriptor/auth answers and a scripted transport — zero
    // network, the REAL policy. Each override delivers results through
    // the deliver* wrappers so every path inherits the supersede guard.
    virtual std::unique_ptr<ws::CentrifugoTransport> createTransport();
    virtual void requestChannelLookup();
    virtual void requestConnectionDescriptor();
    virtual void requestGuestJwt(bool isRefresh);

    // Session-guarded result delivery — the ONLY ways results re-enter
    // the state machine (overrides must call these, never touch private
    // handlers directly). requestSession is the sessionId captured when
    // the request was made — synchronous deliveries pass currentSession().
    [[nodiscard]] quint64 currentSession() const { return sessionId_; }
    void deliverLookupResult(LookupResult result, quint64 requestSession);
    void deliverDescriptorResult(DescriptorResult result, quint64 requestSession);
    void deliverGuestJwtResult(AuthResult result, bool isRefresh, quint64 requestSession);

    // 02-03: the backfill I/O edge + its session-guarded delivery — the
    // offline suite scripts a canned HistoryPage through the wrapper to
    // prove ordering, dedupe, and the stale-session drop without the
    // network. requestHistory runs only when a channel id is known.
    virtual void requestHistory();
    void deliverHistoryResult(HistoryResult result, quint64 requestSession);

    // 04-05 (G-04-5): the send-verification I/O edge — the same shape as the
    // backfill seam so the offline suite can script the answer. It fetches ONE
    // history page when expired sends need proof that they were published; the
    // delivery carries the same supersede guard as every other result.
    virtual void requestVerificationHistory();
    void deliverVerificationResult(HistoryResult result, quint64 requestSession);

    // 04-10 (CR-02): the send write edge, scripted synchronously by the
    // offline domain suite. Production delegates to the authenticated
    // KickWrite seam; the real settlement policy remains in this class.
    virtual void requestSendMessage(const QString &content,
                                    UserId broadcasterUserId,
                                    const QString &replyToId,
                                    KickWrite::WriteCallback done);

    // 04-14 (WR-03): the profile-read edge, scripted synchronously by the
    // offline domain suite. Production delegates to write_.fetchUser; the
    // refresh-first/session-guard policy remains in this class.
    virtual void requestUserProfileById(qint64 userId, KickWrite::ProfileCallback done);

    // 04-07 (G-04-12): the delete write edge, scripted synchronously by the
    // offline domain suite. Production delegates to the same authenticated
    // KickWrite seam; no socket or HTTP request is needed to prove outcome
    // correlation and local-removal gating.
    virtual void requestDeleteMessage(const QString &uuid,
                                      KickWrite::VoidCallback done);

    // CR-01: the non-delete write edges used by the offline domain suite.
    // Production delegates to the same authenticated KickWrite seam; tests
    // record the exact broadcaster/target/verb and defer completion so the
    // real request-owned settlement policy can be exercised without I/O.
    virtual void requestBanUser(qint64 broadcasterUserId, qint64 userId,
                                int durationMinutes, const QString &reason,
                                KickWrite::VoidCallback done);
    virtual void requestUnbanUser(qint64 broadcasterUserId, qint64 userId,
                                  KickWrite::VoidCallback done);

    // ── The replay seam (02-08) ────────────────────────────────────────
    // The single live-frame entry point, moved here from the private
    // live-frames block so the offline replay harness can feed captured
    // frames through the EXACT production dispatch. No second classifier:
    // production callers still reach it only through the transport.
    void handleLine(const QString &line);

private:
    // ── The D-09 ladder ─────────────────────────────────────────────
    void startLookup(const QString &slug);
    void handleLookupResult(LookupResult result);
    void writeIdCache(const QString &slug, const ChannelIds &ids);
    [[nodiscard]] std::optional<ChannelIds> readIdCache(const QString &slug) const;

    // ── Bring-up (descriptor → JWT → validated open → connect → subs) ──
    void beginBringup();
    void handleDescriptorResult(DescriptorResult result);
    void handleAuthResult(AuthResult result);
    void openTransport(const QUrl &validatedUrl, const QString &jwt);
    void teardownTransport();
    // Initial bring-up failure → the plain "Couldn't open" panel variant;
    // reconnect-attempt failure → the next backoff rung. One policy, two
    // call sites (state decides which).
    void handleBringupFailure(const QString &detail);
    void failLookup(const QString &reason);

    // ── Live frames ──────────────────────────────────────────────────
    void scheduleReconnect();
    void handleAuthResult(AuthResult result, bool isRefresh);
    void applyTerminalPolicy(int closeCode, const QString &reason);
    void maybeDeclareSustainedOffline();
    [[nodiscard]] bool retryLoopActive() const;

    // ── History backfill (02-03, RESEARCH Pattern 3) ──────────────────
    void handleHistoryResult(HistoryResult result);
    // Pattern 3's live-row seam: while the page is in flight, live rows
    // buffer — appending them now would invert chronology when the older
    // page rows land (Pitfall P-3).
    void appendOrBufferLive(std::shared_ptr<const Message> row);
    int flushPendingLiveRows();

    // ── Reply resolution (02-04, RESEARCH Pattern 6) ────────────────────
    // Ring hit, in-band copy, empty — in that order. The parent's color
    // was floored when the parent row was built; a hit reuses it
    // verbatim (T-02-18) and the floor is never recomputed anywhere
    // downstream. The result rides the Message immutably.
    Message::ReplyContext resolveReply(const QString &parentId,
                                       const QString &fallbackAuthor,
                                       const QString &fallbackSnippet,
                                       const QVector<Message::Segment> &fallbackSegments) const;

    void assertGuiThread() const;

    // ── Send path (04-02) ─────────────────────────────────────────────
    // The write result settles one in-flight unit (endSend) and emits the
    // vocabulary reason plus the failed body. Several sends may be in flight
    // at once (no-cooldown ruling, 2026-11-24); each settles on its own.
    // Unauthorized gets exactly ONE refresh+retry, then surfaces unauthorized.
    // localId is the optimistic row's stable id; a final failure drops it
    // BEFORE the sendFailed emission, while the 401-then-retry window keeps
    // it (the send is still in flight).
    void handleSendResult(WriteResult result, quint64 session, const QString &body,
                          const QString &restoreText, const QString &replyToId,
                          bool retried, const QString &localId,
                          const QString &requestId);
    // `body` is the wire text (native names already tokenised); `restoreText`
    // is what the user typed, handed back verbatim on any failure.
    void startSend(const QString &body, const QString &restoreText,
                   const QString &replyToId, bool retried,
                   const QString &localId, const QString &requestId);
    // 04-04: request the channel-role document once per session after a
    // successful lookup, only when a token exists. Any failure leaves the
    // gate at (unknown, false) — fail-open, server 403 authoritative.
    void fetchChannelRole();
    // 04-04: the shared moderation completion shape. `request` issues the
    // write (re-invoked once after a 401 refresh); `onSuccess` runs before
    // the success signal and reports whether the local effect happened
    // (delete's removal). An absent callback means the verb succeeded.
    // `deleteRequestId` correlates delete's local-outcome-gated result and is
    // preserved across the one refresh/retry. For non-delete verbs,
    // `targetUserId` and `correlatedRequestId` bind every completion to the
    // explicit gesture. The target/verb remain the caller's — no shared
    // "current target" state exists here either.
    void startModeration(const QString &verb, qint64 targetUserId,
                         const QString &correlatedRequestId,
                         std::function<void(KickWrite::VoidCallback)> request,
                         std::function<bool()> onSuccess, bool retried,
                         const QString &deleteRequestId);
    [[nodiscard]] static QString reasonForModerationFailure(const WriteError &error);
    // G-04-12 / CR-03: MessageDeletedEvent and the DELETE HTTP completion are
    // unordered. Remember exact non-empty wire ids in this session so a later
    // callback can recognize an already-applied deletion without accepting an
    // unknown or pre-request target. The WebSocket tag is success evidence only;
    // both tags suppress every later publication. Bounded and reset with all
    // send state.
    void rememberServerDelete(const QString &messageId, bool fromWebSocket);
    [[nodiscard]] bool serverDeleteObserved(const QString &messageId) const;
    [[nodiscard]] bool serverDeleteObservedAfter(const QString &messageId,
                                                 quint64 requestSequence) const;
    // One exact-id application path for rendered rows, the model flush queue,
    // and the backfill live buffer. Returns whether any local copy was removed.
    bool applyServerDelete(const QString &messageId, bool fromWebSocket);
    // 1 s sweep while pendingSends_ is non-empty. An entry older than 15 s of
    // CONNECTED time stops waiting for its echo and is VERIFIED against one
    // history page before it settles (G-04-5): a send whose frame was missed
    // (a socket still subscribing when the POST went out, or a reconnect gap)
    // has still been published server-side, and "no frame" is NOT "not
    // published". A verified wire id resolves the dimmed row in place with the
    // page's authoritative identity; a wire id the page does not carry settles
    // as sendFailed("unconfirmed", body) — drop the row, hand the exact body
    // back. The window measures CONNECTED time only: while the transport is not
    // Connected no send expires (the echo is most likely just late across a gap).
    void sweepPendingSends();
    // The verification fetch + its settle pass. ONE page settles every entry
    // marked verifying — never one fetch per send. No readable history (the
    // manual-chatroom-ID rung) or a failed page settles them as unconfirmed:
    // the pre-G-04-5 behaviour is the fallback, never a hang and never a lie.
    void beginSendVerification();
    void handleVerificationResult(HistoryResult result);
    // G-04-4: an expired send keeps a bounded record (wire id -> body) so a
    // late echo can prove the message landed and retract the restored text.
    void tombstone(const QString &messageId, const QString &text, qint64 nowMs);
    void pruneTombstones(qint64 nowMs);
    // Cleared/stopped at every sessionId_ bump (open, close, stop).
    void clearPendingSends();
    // A redelivered frame: already in the rendered model or buffered behind
    // the in-flight backfill. One row, ever.
    [[nodiscard]] bool isEchoDuplicate(const QString &messageId) const;
    [[nodiscard]] static QString reasonForWriteFailure(WriteFailure failure);

    KickRest rest_;
    KickWrite write_;
    RawFrameLog frameLog_; // off by default (D-17) — the transport sinks both ways
    std::unique_ptr<ws::CentrifugoTransport> transport_;
    ExponentialBackoff backoff_;

    std::function<QString()> tokenProvider_;
    std::function<void(std::function<void(bool)>)> refreshHandler_;
    UserId userId_{}; // the broadcaster id this source's lookup produced

    // 04-05: the optimistic send row. The returned uuid maps to the row's
    // stable local id (the echo resolves that row), the typed body (the sweep
    // restores it in the composer when the echo never arrives — the wire body
    // may carry emote tokens the user never typed), and the sent-at clock.
    struct PendingSend {
        QString requestId;
        QString localId;
        QString text;
        qint64 sentAtMs = 0;
        // G-04-5: past the echo window, awaiting the ONE verification page
        // that decides whether the send landed. The row stays dimmed until
        // that answer arrives — an echo during the wait still resolves it.
        bool verifying = false;
    };
    static constexpr qint64 kSendExpiryMs = 15000;
    qint64 sendExpiryMs_ = kSendExpiryMs;
    QHash<QString, PendingSend> pendingSends_;
    QTimer sendExpiryTimer_; // armed only while pendingSends_ has entries
    bool verificationInFlight_ = false; // one page at a time settles all verifying

    // G-04-4: sends that expired without an echo, kept briefly by wire id. If
    // the echo (or any authoritative row for that id) shows up late, the row is
    // inserted and sendConfirmedLate retracts the text the composer restored.
    struct ExpiredSend {
        QString text;
        qint64 expiredAtMs = 0;
    };
    QHash<QString, ExpiredSend> expiredSends_;
    static constexpr int kMaxTombstones = 32;
    static constexpr qint64 kTombstoneTtlMs = 600000; // 10 min

    // G-04-12 / CR-03: session-scoped server-delete observations. The sequence
    // makes "after this request started" explicit; the source tag separates
    // WebSocket success evidence from HTTP-only publication suppression. The
    // cap bounds untrusted feed memory. Duplicate ids refresh their sequence,
    // preserve a prior true WebSocket flag, and never grow the map.
    struct ServerDeleteObservation {
        quint64 sequence = 0;
        bool fromWebSocket = false;
    };
    static constexpr int kMaxServerDeleteObservations = 128;
    QHash<QString, ServerDeleteObservation> serverDeleteObservations_;
    quint64 serverDeleteSequence_ = 0;

    // The signed-in identity (composition-root supplied; empty/0 = signed
    // out). Used only to build the optimistic row's author and sender id.
    QString selfDisplayName_;
    qint64 selfUserId_ = 0;

    // Session state. sessionId_ is the supersede guard: every async
    // callback captures it and goes stale the moment a new open(), a
    // close(), or a stop() bumps it.
    QUuid clientUuid_; // fresh client identity per open; kept across retries
    QString jwt_;      // this session's guest token — never outlives the transport (V3/V7)
    QUrl validatedUrl_;
    QString slug_;
    // 261208-sub-badges: this channel's authored subscriber ladder (from the
    // channel GET, or the id cache when the lookup is blocked). Reset on every
    // open/close so a previous channel's art can never leak forward.
    QVector<SubscriberBadgeTier> subscriberBadges_;
    ChatroomId chatroomId_{};
    ChannelId channelId_{}; // 0 on the manual rung — channel_* feeds need it
    quint64 sessionId_ = 0;
    int v2SubscribeId_ = 0; // the marker reply's command id (A4)
    bool markerSeen_ = false;
    // 02-03 backfill state: one page per open (D2-11 — reconnect markers
    // never re-fetch; the ring already holds this open's rows); live rows
    // buffer behind the in-flight fetch and flush in order after it.
    bool historyRequested_ = false;
    bool backfillPending_ = false;
    std::vector<std::shared_ptr<const Message>> pendingLiveRows_;
    qint64 dropStartedMs_ = 0; // 0 = live coverage has not been lost
    // The connect-reply facts plan 04's timers arm from — integers per the
    // armed-from-reply contract, recorded here the moment they arrive.
    qint64 connectTtlSeconds_ = 0;
    qint64 connectPingSeconds_ = 0;
    // ── Plan-04 policy state (the offline suite observes these) ────────
    TerminalLadder terminalLadder_;        // consecutive-terminal rung
    qint64 sustainedOfflineThresholdMs_ = kSustainedOfflineMs;
    int sustainedRowsInserted_ = 0;        // exactly-once proof (D-16)
    int reconnectAttemptsScheduled_ = 0;   // the never-give-up proof
    qint64 ttlOverrideSeconds_ = 0;        // --lifecycle-smoke dev seam
    bool reconnectPending_ = false;        // one in-flight retry attempt
    bool stopping_ = false;
    // 04-04: one channel-role request per session, and its verdict cleared at
    // every session bump (open/close) so no previous channel's role leaks.
    bool modRoleRequested_ = false;
};

} // namespace whisper::kick
