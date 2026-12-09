#pragma once

#include "chat/Message.h"
#include "chat/Mention.h"

#include <QAbstractListModel>
#include <QTimer>
#include <QVariantList>

#include <deque>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace whisper {

// Batched list model (Pattern 5 — insert-storm insurance). enqueue() only
// appends to a pending queue; a single ~16ms single-shot QTimer flush emits
// ONE rowsInserted per flush, and the row store trims at the shared cap.
class ChatMessageModel : public QAbstractListModel
{
    Q_OBJECT
public:
    enum Roles {
        AuthorRole = Qt::UserRole + 1,
        IdentityColorRole,
        DisplayTextRole,
        TimeTextRole,
        RowKindRole,
        SystemTextRole,
        EventKindRole,
        // 02-04: the reply header's whole data, plus the row's wire
        // identity (plan 05's scroll anchor lands on messageId next).
        MessageIdRole,
        ReplyAuthorRole,
        ReplySnippetRole,
        ReplyColorRole,
        // 02-06: parse-side groundwork for Phase 3's emote pipeline —
        // badges as {type, text} maps and ordered segments as
        // {kind, text, emoteId} maps, pre-built in C++. No Phase 2
        // delegate consumes them (rendering is Phase 3, REND-01).
        BadgesRole,
        SegmentsRole,
        // 04-04: the moderation target. Appended LAST (the additive-role
        // rule); an empty QVariant when absent — never a fabricated zero
        // (T-04-22). QML gates every mod affordance on `senderId > 0`.
        SenderIdRole,
        // 04-05 (SEND-02 amendment): true while a locally-inserted send row
        // awaits its echo — the delegate dims it. Appended LAST (the
        // additive-role rule); every other row is false.
        PendingRole,
        // 05-04 (MENT-01, D5-09/D5-10/D5-17): the STORED mention boolean.
        // Computed exactly once at enqueue for RowKind::Message rows with
        // Provenance::Live, beside the row — never in data(), never in QML,
        // never retroactively. Appended LAST (the additive-role rule); Plan 19
        // renders it with the locked 2px accent bar + 6% tint.
        MentionRole,
        // 261208-reply-emotes: the reply header's parent runs, pre-built by the
        // same segment splitter as the body. Appended LAST (the additive-role
        // rule); empty for every non-reply row.
        ReplySegmentsRole,
    };

    explicit ChatMessageModel(QObject *parent = nullptr);

    // 03-03 Task 2: chat-owned resolver seam — a plain callable keeps this
    // header independent of emotes/ (no catalog include at the type level).
    // The Application composition root binds EmoteCatalog::resolveAliases.
    using AliasResolver =
        std::function<QVector<Message::Segment>(const QVector<Message::Segment> &)>;
    void setAliasResolver(AliasResolver resolver)
    {
        aliasResolver_ = std::move(resolver);
    }

    // 2026-12-02 emote fix: the outgoing counterpart of the alias resolver.
    // KickChatSource asks the model to turn a typed body into its wire text
    // (native names become [emote:id:name]); the header stays free of emotes/.
    // No rewriter bound → the body is sent verbatim.
    using SendRewriter = std::function<QString(const QString &)>;
    void setSendRewriter(SendRewriter rewriter)
    {
        sendRewriter_ = std::move(rewriter);
    }
    [[nodiscard]] QString rewriteOutgoingBody(const QString &text) const
    {
        return sendRewriter_ ? sendRewriter_(text) : text;
    }

    // 03 CR-02: composition-root side-effect seam. Invoked ONCE per enqueued
    // message at the live/history insert boundary — never from data()/a QML
    // role read, which runs repeatedly. The model stays independent of
    // emotes/; Application binds the native-name observer here.
    using MessageObserver = std::function<void(const QVector<Message::Segment> &)>;
    void setMessageObserver(MessageObserver observer)
    {
        messageObserver_ = std::move(observer);
    }

    // ── 05-04 (MENT-01): the injected mention identity ────────────────────
    // D5-09: the composition root seeds this from AuthController/TokenStore.
    // The model never reads settings or auth itself. Replacing the context
    // affects only future enqueues — no stored row is rewritten (D5-17).
    void setMentionContext(const MentionContext &context);
    // Identity-only update for a mid-session sign-in/out: the session's
    // confirmed own-send ids are PRESERVED (D5-10 completeness), and still no
    // existing row is rescanned.
    void setMentionIdentity(const MentionIdentity &identity);
    [[nodiscard]] const MentionContext &mentionContext() const { return mentionContext_; }

    // D5-10: a confirmed own send's wire id stays eligible as a mention
    // parent for the WHOLE source session — no cap, no recency eviction, no
    // age bound. Cleared only at session teardown.
    void rememberOwnMessageId(const QString &messageId);
    void clearOwnMessageIds();

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    // Queues a row; the quiet-channel hint is auto-removed when the first
    // chat-message row is enqueued (idempotent: a second hint is dropped).
    void enqueue(std::shared_ptr<const Message> message);

    // 02-10 / IN-02: synchronous flush seam for the offline replay harness —
    // it calls the one existing flush path, never a second insert path.
    void flushPendingNow();

    // Drops everything (channel switch / close).
    void clear();

    // WR-04: the emptiness test markConnected() needs — rendered rows OR
    // rows still queued behind the ~16ms flush both count as content, so
    // the quiet-channel hint can never ride with an in-flight gap row.
    [[nodiscard]] bool hasRenderedOrQueuedRows() const
    {
        return !rows_.empty() || !pending_.empty();
    }

    // 02-05: stable row identity for the scroll anchor (RESEARCH Pattern
    // 8). The wire id when the wire supplied one (non-empty); otherwise a
    // local sequence id minted ONCE at insert time — every row is
    // addressable, never an invented wire id, and the id never moves
    // under a trim or a hint removal.
    Q_INVOKABLE QString idAt(int row) const;
    Q_INVOKABLE int indexOfId(const QString &id) const;

    // 04-04 (Pattern 8): a live delete removes exactly the addressed row,
    // through the SAME rows_/ids_ lockstep the hint removal uses. The id may
    // be either the retained effective id or the row's immutable wire id:
    // resolvePending deliberately keeps ids_ stable while MessageIdRole adopts
    // the wire UUID (G-04-12). Returns false (and emits nothing) for an absent
    // id — so the later server event for a row we already removed locally is a
    // silent no-op, never a second removal (T-04-26). A row still queued in
    // pending_ is not yet visible: nothing is removed and false is returned
    // (documented choice). Never emits rowsTrimmed — the view treats that as a
    // front trim.
    bool removeById(const QString &id);

    // CR-03: server deletion must cover every local copy of the exact wire
    // id. Queued copies are erased silently before the next flush; at most
    // one rendered copy is then removed through the normal lockstep model
    // path. Surviving ids never move and rowsTrimmed is never emitted.
    bool removeByIdEverywhere(const QString &wireId);

    // 04-05 (SEND-02 amendment): the optimistic send row. Inserted
    // SYNCHRONOUSLY through the ONE existing insert path (the queue is
    // flushed in this same call, so the row is visible in the same
    // event-loop turn as the Enter) with PendingRole true. The message must
    // carry NO wire id; the model mints the stable local id and returns it.
    // The echo is still the only authority that flips pending -> confirmed.
    QString appendPendingChat(std::shared_ptr<const Message> message);

    // Replaces a pending row's message IN PLACE (ids_ never moves — the
    // 02-05 stable-identity contract), flips PendingRole false, and emits
    // dataChanged for the row's full role range. Returns false without
    // emitting when the id is no longer resident (dropped by a failure or
    // a cap trim), so a late echo can never insert a second row.
    bool resolvePending(const QString &localId,
                        std::shared_ptr<const Message> confirmed);

    // Read accessors for the pending state (the --live-send diagnostic and
    // tests assert them; QML reads the PendingRole instead).
    Q_INVOKABLE bool isPendingAt(int row) const;
    [[nodiscard]] bool pendingById(const QString &id) const;

    // A redelivered frame is a duplicate when a rendered row already carries
    // that WIRE id. Resolved send rows keep their local id in ids_, so
    // indexOfId is not enough; this bounded scan (cap = 1000) is the honest
    // check and the echo path is rare.
    [[nodiscard]] bool containsMessageId(const QString &messageId) const;

    // The same question asked of the rows still waiting for the ~16 ms flush.
    // A chat row's insert is queued; for one flush window it is real (it WILL
    // be shown) yet invisible to containsMessageId. The echo correlation must
    // see it — otherwise a send whose echo won the race arms a pending entry
    // for a message already in chat, and the entry's expiry later flips the
    // dimmed row into a second copy (G-04-6).
    [[nodiscard]] bool containsQueuedMessageId(const QString &messageId) const;

    // 04-04: the card's recent-message list — chat rows from one sender,
    // newest first, capped at `limit`. Pure model read: the card builds no
    // request, and no profile field is involved. Each entry is
    // {messageId, displayText, timeText}.
    Q_INVOKABLE QVariantList recentMessages(qint64 userId, int limit = 6) const;

    // 261209-mention-compose: the composer's @mention suggestion source — the
    // channel's distinct recent chatters, newest activity first, narrowed by
    // a case-insensitive prefix. A pure local read over live AND history chat
    // rows; system/event/hint rows never qualify and the signed-in user's own
    // name is omitted (mentioning yourself resolves to nobody). Each entry is
    // {name, color}. A non-positive limit is an empty result, matching
    // recentMessages — never an unbounded scan.
    Q_INVOKABLE QVariantList mentionCandidates(const QString &prefix,
                                               int limit = 8) const;

signals:
    // 02-01 Task 3 (Pattern 5 — one counter signal): emitted exactly once
    // per flushPending, right after endInsertRows, carrying the number of
    // JUST-INSERTED rows whose rowKind is Message AND whose provenance is
    // Live. System, Hint, and History rows never count. TabListModel
    // connects this per tab to drive the unread badge.
    void contentRowsInserted(int liveContentRows);

    // 02-05 (RESEARCH Pattern 7): emitted inside trimToCap BEFORE
    // beginRemoveRows — QML learns the coming removal is a trim and
    // captures the scroll anchor while the geometry is still
    // pre-removal. firstStableId is the id of the row that becomes
    // index 0 after the trim: the fallback anchor when the captured
    // row was itself evicted.
    void rowsTrimmed(int removed, QString firstStableId);

    // 05-04 (D5-10/D5-13): exactly ONE emission per qualifying LIVE message,
    // however many trigger forms matched. Carries the wire id when the wire
    // supplied one (empty otherwise); Plan 06's away gate keys the chime off
    // the row, not this payload. History, signed-out, pending own-send and
    // own-sender rows never reach it.
    void mentionDetected(const QString &messageId);

private:
    void flushPending();
    void trimToCap();
    void removeHintRow();
    void assertGuiThread() const;
    // 05-04: the ONE classification point (RowKind::Message + Live only).
    [[nodiscard]] bool classifyMention(const Message &message) const;
    // 05-04: rows_/ids_/rowPending_/rowMentions_ and pending_/pendingMentions_
    // must always agree in size; asserted before and after every mutation.
    void assertMentionStateLockstep() const;

    std::deque<std::shared_ptr<const Message>> rows_;
    // Parallel to rows_: each row's effective id (wire id, or the
    // locally-minted sequence id for wire-less rows).
    std::deque<QString> ids_;
    // Parallel to rows_: true only for an optimistic send row awaiting its
    // echo. Every rows_ mutation site keeps this in lockstep (the same
    // discipline ids_ follows); resolvePending flips it in place without
    // moving the id.
    std::deque<bool> rowPending_;
    // 05-04: parallel to rows_/ids_/rowPending_ — the STORED mention boolean
    // for each rendered row. Never recomputed from data().
    std::deque<bool> rowMentions_;
    std::vector<std::shared_ptr<const Message>> pending_;
    // 05-04: parallel to pending_ — the classification carried from enqueue
    // to the single flush insertion.
    std::vector<bool> pendingMentions_;
    // 05-04: the injected identity + session-lifetime own-send ids. Identity
    // changes affect future enqueues only; own ids survive them.
    MentionContext mentionContext_;
    // Non-owning callable bound once at the composition root; empty in the
    // offline harness, where the frozen {kind,text,emoteId} maps stay intact.
    AliasResolver aliasResolver_;
    MessageObserver messageObserver_;
    SendRewriter sendRewriter_;
    QTimer flushTimer_; // single-shot, ~16ms
    bool hintActive_ = false;
    int localSeq_ = 0; // mint counter for wire-less rows

    static constexpr int kFlushIntervalMs = 16;
};

} // namespace whisper
