#include "chat/ChatMessageModel.h"

#include <QCoreApplication>
#include <QSet>
#include <QThread>

#include <cstddef>

namespace whisper {

namespace {

// 02-06: role-data shaping - the ONLY place Message's badge/segment value
// types become QML maps. Badges: {type, text, imageUrl, count} pairs; segments:
// {kind: "text"|"emote", text, emoteId} with an emote run's text carrying
// the NAME (Phase 3's alt text). Phase 2 delegates consume none of this;
// the map shapes are the frozen contract Phase 3 renders.
QVariantList badgesToVariant(const QVector<Message::Badge> &badges)
{
    QVariantList list;
    for (const Message::Badge &badge : badges) {
        QVariantMap map;
        map.insert(QStringLiteral("type"), badge.type);
        map.insert(QStringLiteral("text"), badge.text);
        // 03-02: additive field on the frozen badge role — legacy entries
        // carry "" and the delegate renders their text instead.
        map.insert(QStringLiteral("imageUrl"), badge.imageUrl);
        // 04-04: the legacy subscriber badge's month count (0 when absent).
        // Additive on the frozen badge role; the card reads it to decide
        // whether the sub-months line renders at all.
        map.insert(QStringLiteral("count"), badge.count);
        list.append(map);
    }
    return list;
}

QVariantList segmentsToVariant(const QVector<Message::Segment> &segments)
{
    QVariantList list;
    for (const Message::Segment &segment : segments) {
        QVariantMap map;
        map.insert(QStringLiteral("kind"),
                   segment.kind == Message::Segment::Kind::Emote
                       ? QStringLiteral("emote")
                       : QStringLiteral("text"));
        map.insert(QStringLiteral("text"), segment.text);
        map.insert(QStringLiteral("emoteId"), segment.emoteId);
        // 03-03 Task 2: additive source tag. Native runs (and text) stay
        // "kick"; only catalog-resolved runs carry "7tv".
        map.insert(QStringLiteral("source"),
                   segment.source == Message::Segment::Source::SevenTV
                       ? QStringLiteral("7tv")
                       : QStringLiteral("kick"));
        // Native emotes are static; catalog-resolved runs carry the flag from
        // EmoteCatalog::resolveAliases. QML appends the animation frame only
        // for animated emotes so static ones keep a stable, cached source.
        map.insert(QStringLiteral("animated"), segment.animated);
        list.append(map);
    }
    return list;
}

} // namespace

ChatMessageModel::ChatMessageModel(QObject *parent)
    : QAbstractListModel(parent)
{
    flushTimer_.setSingleShot(true);
    flushTimer_.setInterval(kFlushIntervalMs);
    connect(&flushTimer_, &QTimer::timeout, this, &ChatMessageModel::flushPending);
}

int ChatMessageModel::rowCount(const QModelIndex &parent) const
{
    if (parent.isValid()) {
        return 0;
    }
    return (int)rows_.size();
}

QVariant ChatMessageModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= (int)rows_.size()) {
        return {};
    }
    const auto &row = rows_[(size_t)index.row()];

    switch (role) {
    case AuthorRole:
        return row->author();
    case IdentityColorRole:
        return row->identityColor();
    case DisplayTextRole:
        return row->displayText();
    case TimeTextRole:
        return row->timeText();
    case RowKindRole:
        return static_cast<int>(row->rowKind());
    case SystemTextRole:
        return row->systemText();
    case EventKindRole:
        return static_cast<int>(row->eventKind());
    case MessageIdRole:
        // Wire id, best-effort: absent stays absent — an empty QVariant,
        // never an invented id.
        if (row->messageId().has_value()) {
            return *row->messageId();
        }
        return {};
    case ReplyAuthorRole:
        return row->replyAuthor();
    case ReplySnippetRole:
        return row->replySnippet();
    case ReplySegmentsRole:
        // 261208-reply-emotes: already-parsed runs; no aliasing here — the
        // header renders the parent exactly as it arrived.
        return segmentsToVariant(row->replySegments());
    case ReplyColorRole:
        // Invalid on the in-band fallback (02-04) — QML reads
        // color.valid as the one-bit fallback signal.
        return row->replyColor();
    case BadgesRole:
        // 02-06: pre-built {type, text} maps — Phase 3 renders the text
        // as plain text (T-02-25); Phase 2 reads nothing here.
        return badgesToVariant(row->badges());
    case SegmentsRole: {
        // 02-06: pre-built ordered {kind, text, emoteId, source} maps —
        // Phase 3 renders Emote runs into images (REND-01). Alias matching
        // happens here, at the single C++ shaping seam; QML never parses
        // content or builds a URL.
        const QVector<Message::Segment> &segments = row->segments();
        if (aliasResolver_) {
            return segmentsToVariant(aliasResolver_(segments));
        }
        return segmentsToVariant(segments);
    }
    case SenderIdRole:
        // 04-04: present → the numeric target; absent → an empty QVariant
        // (the same shape MessageIdRole uses), so QML's `senderId > 0`
        // gate is never satisfied by a fabricated zero (T-04-22).
        if (row->senderUserId().has_value()) {
            return static_cast<qint64>(*row->senderUserId());
        }
        return {};
    case PendingRole:
        // 04-05: true only for an optimistic send row awaiting its echo.
        return rowPending_[(size_t)index.row()];
    case MentionRole:
        // 05-04: the STORED classification — read only, never recomputed.
        return static_cast<bool>(rowMentions_[(size_t)index.row()]);
    }
    return {};
}

QHash<int, QByteArray> ChatMessageModel::roleNames() const
{
    QHash<int, QByteArray> roles;
    roles[AuthorRole] = "author";
    roles[IdentityColorRole] = "identityColor";
    roles[DisplayTextRole] = "displayText";
    roles[TimeTextRole] = "timeText";
    roles[RowKindRole] = "rowKind";
    roles[SystemTextRole] = "systemText";
    roles[EventKindRole] = "eventKind";
    roles[MessageIdRole] = "messageId";
    roles[ReplyAuthorRole] = "replyAuthor";
    roles[ReplySnippetRole] = "replySnippet";
    roles[ReplyColorRole] = "replyColor";
    roles[ReplySegmentsRole] = "replySegments";
    // 02-06: Phase 3's render data — exposed now, consumed next phase
    // (no Phase 2 delegate reads them).
    roles[BadgesRole] = "badges";
    roles[SegmentsRole] = "segments";
    roles[SenderIdRole] = "senderId";
    roles[PendingRole] = "pending";
    // 05-04: Plan 19's delegate binds this exact name.
    roles[MentionRole] = "mention";
    return roles;
}

// ── 05-04 (MENT-01): identity injection and one-time classification ──────

void ChatMessageModel::setMentionContext(const MentionContext &context)
{
    // A fresh context (source creation / session open). Stored rows are never
    // rewritten: mention state was fixed at their enqueue (D5-17).
    mentionContext_ = context;
}

void ChatMessageModel::setMentionIdentity(const MentionIdentity &identity)
{
    // Mid-session identity change: future enqueues only. The own-send id set
    // belongs to the session, not the identity, and is preserved.
    mentionContext_.identity = identity;
}

void ChatMessageModel::rememberOwnMessageId(const QString &messageId)
{
    if (messageId.isEmpty()) {
        return;
    }
    // Uncapped by design: a reply to ANY send confirmed during this session is
    // a mention until teardown (D5-10).
    mentionContext_.ownMessageIds.insert(messageId);
}

void ChatMessageModel::clearOwnMessageIds()
{
    mentionContext_.ownMessageIds.clear();
}

bool ChatMessageModel::classifyMention(const Message &message) const
{
    // D5-13/D5-17 (A05-MENT-HISTORY): only Live Message rows are classified,
    // and only while the identity is known. History/backfill rows never alert.
    return message.rowKind() == RowKind::Message
           && message.provenance() == Provenance::Live
           && messageMentions(message, mentionContext_);
}

void ChatMessageModel::assertMentionStateLockstep() const
{
    [[maybe_unused]] const size_t rows = rows_.size();
    Q_ASSERT(ids_.size() == rows);
    Q_ASSERT(rowPending_.size() == rows);
    Q_ASSERT(rowMentions_.size() == rows);
    Q_ASSERT(pendingMentions_.size() == pending_.size());
}

void ChatMessageModel::enqueue(std::shared_ptr<const Message> message)
{
    assertGuiThread();
    assertMentionStateLockstep();
    if (!message) {
        return;
    }

    // 05-04 (D5-17): classify ONCE here, before anything can move the row,
    // and retain the result locally so the pending/rendered containers carry
    // the identical value. Only Live Message rows can be true.
    const bool mentions = classifyMention(*message);

    // CR-02: observe parsed segments once at the insert boundary — BEFORE the
    // shared_ptr moves into pending_. Both live and history rows arrive here,
    // and no QML role read can re-trigger the side effect.
    if (messageObserver_) {
        messageObserver_(message->segments());
    }

    if ((message->rowKind() == RowKind::Message || message->rowKind() == RowKind::Event)
        && hintActive_) {
        // The quiet-channel hint disappears when the first content row
        // arrives — a live event row is content too (02-02: a channel
        // with subs/raids flowing is not "quiet").
        removeHintRow();
    } else if (message->rowKind() == RowKind::Hint && hintActive_) {
        return; // idempotent — one hint row at most
    } else if (message->rowKind() == RowKind::Hint) {
        hintActive_ = true;
    }

    // Capture the wire id before the message moves (the signal payload; empty
    // for wire-less rows — Plan 06 keys the chime off the row, not this id).
    const QString mentionedId = message->messageId().value_or(QString());
    pending_.push_back(std::move(message));
    pendingMentions_.push_back(mentions);
    assertMentionStateLockstep();
    // Arm the flush BEFORE announcing the mention: a slot that re-enters
    // (flushPendingNow / clear / removeByIdEverywhere) then always sees a
    // fully-settled model, matching the rest of this file's "emit after the
    // complete state change" invariant. A re-entrant flush simply empties
    // pending_, so the armed timer later fires as a no-op.
    if (!flushTimer_.isActive()) {
        flushTimer_.start();
    }
    if (mentions) {
        Q_EMIT mentionDetected(mentionedId);
    }
}

void ChatMessageModel::flushPendingNow()
{
    flushPending();
}

QString ChatMessageModel::appendPendingChat(std::shared_ptr<const Message> message)
{
    assertGuiThread();
    assertMentionStateLockstep();
    if (!message) {
        return {};
    }
    // Same boundary observation the queued path runs (CR-02): the optimistic
    // row's segments are empty, but the confirmed echo's are not — resolve
    // observes those. Calling it here keeps one rule.
    if (messageObserver_) {
        messageObserver_(message->segments());
    }
    // The quiet-channel hint disappears under the first content row exactly
    // as it does on the queued path.
    if ((message->rowKind() == RowKind::Message || message->rowKind() == RowKind::Event)
        && hintActive_) {
        removeHintRow();
    }
    // The SAME insert path (one begin/end burst, one trim) — flushed NOW so
    // the row is visible in the same event-loop turn as the Enter. The row
    // is last, so ids_.back()/rowPending_.back() are its own entries.
    //
    // 05-04 (D5-10): an optimistic OWN send is explicitly a non-mention at
    // this point, and its stored boolean is never re-evaluated when the echo
    // resolves — even if the identity changes first. No signal fires.
    pending_.push_back(std::move(message));
    pendingMentions_.push_back(false);
    flushPending();
    if (rows_.empty()) {
        return {};
    }
    rowPending_.back() = true;
    // The insert burst above ran while this row's flag was still false
    // (flushPending pushes false), so a delegate built from rowsInserted read
    // pending == false and nothing would ever tell it otherwise. Notify the
    // one role that changed so the dimmed "sending" style is guaranteed.
    {
        const int pendingRow = static_cast<int>(rows_.size()) - 1;
        const QModelIndex pendingIndex = index(pendingRow, 0);
        Q_EMIT dataChanged(pendingIndex, pendingIndex, {PendingRole});
    }
    assertMentionStateLockstep();
    return ids_.back();
}

bool ChatMessageModel::resolvePending(const QString &localId,
                                      std::shared_ptr<const Message> confirmed)
{
    assertGuiThread();
    assertMentionStateLockstep();
    if (!confirmed) {
        return false;
    }
    const int row = indexOfId(localId);
    if (row < 0) {
        // Already removed (a reported failure, or a cap trim): the send was
        // already settled. Emit nothing and let the caller skip the insert.
        return false;
    }
    if (messageObserver_) {
        messageObserver_(confirmed->segments());
    }
    // IN PLACE: ids_ keeps the stable local id (02-05 — a row id never moves
    // on a resolution), only the immutable message and the pending flag
    // change. 05-04: the stored mention boolean is deliberately NOT
    // reclassified — a pending own send stayed a non-mention at enqueue and
    // changing identity before the echo never rewrites it.
    rows_[(size_t)row] = std::move(confirmed);
    rowPending_[(size_t)row] = false;
    const QModelIndex changed = index(row, 0);
    QVector<int> roles;
    // Notify every role through the last additive one: a confirmed echo can
    // now supply reply segments (ReplySegmentsRole) that the optimistic row
    // lacked, and a range stopping at MentionRole would leave the reply
    // header stale.
    roles.reserve(ReplySegmentsRole - AuthorRole + 1);
    for (int role = AuthorRole; role <= ReplySegmentsRole; ++role) {
        roles.append(role);
    }
    Q_EMIT dataChanged(changed, changed, roles);
    assertMentionStateLockstep();
    return true;
}

bool ChatMessageModel::isPendingAt(int row) const
{
    if (row < 0 || row >= (int)rows_.size() || row >= (int)rowPending_.size()) {
        return false;
    }
    return rowPending_[(size_t)row];
}

bool ChatMessageModel::pendingById(const QString &id) const
{
    const int row = indexOfId(id);
    return row >= 0 && rowPending_[(size_t)row];
}

bool ChatMessageModel::containsMessageId(const QString &messageId) const
{
    if (messageId.isEmpty()) {
        return false;
    }
    for (const auto &row : rows_) {
        if (row->messageId().has_value() && *row->messageId() == messageId) {
            return true;
        }
    }
    return false;
}

bool ChatMessageModel::containsQueuedMessageId(const QString &messageId) const
{
    if (messageId.isEmpty()) {
        return false;
    }
    for (const auto &row : pending_) {
        if (row->messageId().has_value() && *row->messageId() == messageId) {
            return true;
        }
    }
    return false;
}

void ChatMessageModel::clear()
{
    assertGuiThread();
    assertMentionStateLockstep();
    flushTimer_.stop();
    pending_.clear();
    pendingMentions_.clear();
    hintActive_ = false;
    if (!rows_.empty()) {
        beginResetModel();
        rows_.clear();
        ids_.clear();
        rowPending_.clear();
        rowMentions_.clear();
        endResetModel();
    }
    assertMentionStateLockstep();
}

void ChatMessageModel::flushPending()
{
    assertGuiThread();
    assertMentionStateLockstep();
    if (pending_.empty()) {
        return;
    }

    // ONE beginInsertRows/endInsertRows per flush, no matter how many rows
    // accumulated during the ~16ms window.
    const int first = (int)rows_.size();
    const int added = (int)pending_.size();
    beginInsertRows(QModelIndex(), first, first + added - 1);
    for (size_t index = 0; index < pending_.size(); ++index) {
        std::shared_ptr<const Message> &row = pending_[index];
        // 02-05: mint the effective id at insert time (Pattern 8). An
        // empty wire id is functionally absent — the local fallback
        // keeps indexOfId("") an honest miss.
        if (row->messageId().has_value() && !row->messageId()->isEmpty()) {
            ids_.push_back(*row->messageId());
        } else {
            ids_.push_back(QStringLiteral("local-%1").arg(localSeq_++));
        }
        rowPending_.push_back(false); // only appendPendingChat flips its own
        // 05-04: the classification carried from enqueue — never recomputed.
        rowMentions_.push_back(static_cast<bool>(pendingMentions_[index]));
        rows_.push_back(std::move(row));
    }
    pending_.clear();
    pendingMentions_.clear();
    endInsertRows();
    assertMentionStateLockstep();

    // 02-01 Task 3 (Pattern 5 — one counter signal): exactly ONE counting
    // emission per flush, right after endInsertRows, covering ONLY the
    // just-inserted CONTENT rows — Message, and Event since 02-02 — that
    // are Live-provenance. History backlog, system, and hint rows never
    // reach a badge.
    int liveContentRows = 0;
    const qint64 selfUserId = mentionContext_.identity.userId;
    for (int row = first; row < first + added; ++row) {
        const auto &message = rows_[(size_t)row];
        const RowKind kind = message->rowKind();
        if ((kind == RowKind::Message || kind == RowKind::Event)
            && message->provenance() == Provenance::Live) {
            // A message the signed-in user sent (typed here, or from Kick web /
            // mobile, or an echo that beat the POST) is never unread for them.
            // Mention classification already excludes self; the badge must too.
            if (selfUserId > 0 && message->senderUserId().has_value()
                && *message->senderUserId() == selfUserId) {
                continue;
            }
            ++liveContentRows;
        }
    }
    Q_EMIT contentRowsInserted(liveContentRows);

    trimToCap();
}

void ChatMessageModel::trimToCap()
{
    assertMentionStateLockstep();
    const int excess = (int)rows_.size() - kMessageBufferCap;
    if (excess <= 0) {
        return;
    }
    // 02-05: BEFORE beginRemoveRows (Pattern 7) — the view captures its
    // scroll anchor against pre-removal geometry on this signal, then
    // compensates once rowsRemoved lands. firstStableId names the row
    // that survives at index 0 — the fallback anchor when the
    // captured row was itself evicted.
    Q_EMIT rowsTrimmed(excess, ids_[(size_t)excess]);
    beginRemoveRows(QModelIndex(), 0, excess - 1);
    rows_.erase(rows_.begin(), rows_.begin() + excess);
    ids_.erase(ids_.begin(), ids_.begin() + excess);
    rowPending_.erase(rowPending_.begin(), rowPending_.begin() + excess);
    // 05-04: the mention entry trims with its row — never leaves a flag behind.
    rowMentions_.erase(rowMentions_.begin(), rowMentions_.begin() + excess);
    endRemoveRows();
    assertMentionStateLockstep();
}

QString ChatMessageModel::idAt(int row) const
{
    if (row < 0 || row >= (int)ids_.size()) {
        return {};
    }
    return ids_[(size_t)row];
}

int ChatMessageModel::indexOfId(const QString &id) const
{
    if (id.isEmpty()) {
        return -1; // empty key is a miss by contract
    }
    for (int row = 0; row < (int)ids_.size(); ++row) {
        if (ids_[(size_t)row] == id) {
            return row;
        }
    }
    return -1;
}

bool ChatMessageModel::removeById(const QString &id)
{
    assertGuiThread();
    assertMentionStateLockstep();
    if (id.isEmpty()) {
        return false; // empty key is a miss by contract
    }
    // A row still queued behind the ~16ms flush is not visible: nothing is
    // removed, and false is returned (documented choice — the row never
    // rendered, so there is nothing to retract).
    for (const auto &pendingRow : pending_) {
        if (pendingRow->messageId().has_value() && *pendingRow->messageId() == id) {
            return false;
        }
    }
    for (int row = 0; row < (int)ids_.size(); ++row) {
        const auto &message = rows_[(size_t)row];
        const bool matchesEffectiveId = ids_[(size_t)row] == id;
        const bool matchesWireId = message->messageId().has_value()
                                   && *message->messageId() == id;
        if (!matchesEffectiveId && !matchesWireId) {
            continue;
        }
        // The same rows_/ids_ lockstep the hint removal uses; ONE removal,
        // and never rowsTrimmed (the view treats that as a front trim).
        beginRemoveRows(QModelIndex(), row, row);
        rows_.erase(rows_.begin() + row);
        ids_.erase(ids_.begin() + row);
        rowPending_.erase(rowPending_.begin() + row);
        rowMentions_.erase(rowMentions_.begin() + row);
        endRemoveRows();
        assertMentionStateLockstep();
        return true;
    }
    return false;
}

bool ChatMessageModel::removeByIdEverywhere(const QString &wireId)
{
    assertGuiThread();
    assertMentionStateLockstep();
    if (wireId.isEmpty()) {
        return false; // empty key is a miss by contract
    }

    // A queued row has no effective model id yet, but its immutable wire id
    // is authoritative. Erase EVERY exact match without model signals: none
    // of these copies has ever been visible, and none may reach a later flush.
    // Walk backwards so the parallel mention entry erases at the same index.
    bool removed = false;
    for (size_t index = pending_.size(); index-- > 0;) {
        const auto &message = pending_[index];
        if (message->messageId().has_value() && *message->messageId() == wireId) {
            pending_.erase(pending_.begin() + (std::ptrdiff_t)index);
            pendingMentions_.erase(pendingMentions_.begin() + (std::ptrdiff_t)index);
            removed = true;
        }
    }

    // Deletion is a point removal, never a front trim. Resolve either the
    // retained effective id or the immutable wire id (a resolved optimistic
    // row keeps its local ids_ entry), and keep all three deques in lockstep.
    for (int row = 0; row < (int)rows_.size(); ++row) {
        const auto &message = rows_[(size_t)row];
        const bool matchesEffectiveId = ids_[(size_t)row] == wireId;
        const bool matchesWireId = message->messageId().has_value()
                                   && *message->messageId() == wireId;
        if (!matchesEffectiveId && !matchesWireId) {
            continue;
        }
        beginRemoveRows(QModelIndex(), row, row);
        rows_.erase(rows_.begin() + row);
        ids_.erase(ids_.begin() + row);
        rowPending_.erase(rowPending_.begin() + row);
        rowMentions_.erase(rowMentions_.begin() + row);
        endRemoveRows();
        assertMentionStateLockstep();
        return true;
    }
    assertMentionStateLockstep();
    return removed;
}

QVariantList ChatMessageModel::recentMessages(qint64 userId, int limit) const
{
    QVariantList list;
    if (userId <= 0 || limit <= 0) {
        return list;
    }
    for (auto it = rows_.rbegin(); it != rows_.rend() && (int)list.size() < limit; ++it) {
        const auto &row = *it;
        if (row->rowKind() != RowKind::Message) {
            continue; // system/event/hint rows are never a sender's messages
        }
        if (!row->senderUserId().has_value() || *row->senderUserId() != userId) {
            continue;
        }
        QVariantMap entry;
        entry.insert(QStringLiteral("messageId"), row->messageId().value_or(QString()));
        entry.insert(QStringLiteral("displayText"), row->displayText());
        entry.insert(QStringLiteral("timeText"), row->timeText());
        // 261208-user-window: the detached history renders the same runs chat
        // does (emotes as pictures). Same alias seam as SegmentsRole.
        const QVector<Message::Segment> &segments = row->segments();
        entry.insert(QStringLiteral("segments"),
                     segmentsToVariant(aliasResolver_ ? aliasResolver_(segments)
                                                      : segments));
        list.append(entry);
    }
    return list;
}

QVariantList ChatMessageModel::mentionCandidates(const QString &prefix, int limit) const
{
    QVariantList list;
    if (limit <= 0) {
        return list;
    }
    const QString self = mentionContext_.identity.displayName;
    const QString selfKey = self.toCaseFolded();
    QSet<QString> seen;
    for (auto it = rows_.rbegin(); it != rows_.rend() && (int)list.size() < limit; ++it) {
        const auto &row = *it;
        if (row->rowKind() != RowKind::Message) {
            continue; // system/event/hint rows are never chatters
        }
        const QString &author = row->author();
        if (author.isEmpty()) {
            continue;
        }
        const QString key = author.toCaseFolded();
        if (seen.contains(key)) {
            continue; // one entry per chatter, at their newest activity
        }
        seen.insert(key);
        if (!selfKey.isEmpty() && key == selfKey) {
            continue; // the signed-in user never suggests themselves
        }
        if (!prefix.isEmpty() && !author.startsWith(prefix, Qt::CaseInsensitive)) {
            continue;
        }
        QVariantMap entry;
        entry.insert(QStringLiteral("name"), author);
        // A row with no valid identity color (rare) omits the key so QML's
        // delegate falls back to the muted token instead of painting black.
        if (row->identityColor().isValid()) {
            entry.insert(QStringLiteral("color"), row->identityColor());
        }
        list.append(entry);
    }
    return list;
}

void ChatMessageModel::removeHintRow()
{
    assertMentionStateLockstep();
    // Not yet flushed — drop from the pending queue (never was visible).
    for (size_t index = 0; index < pending_.size(); ++index) {
        if (pending_[index]->rowKind() == RowKind::Hint) {
            pending_.erase(pending_.begin() + (std::ptrdiff_t)index);
            pendingMentions_.erase(pendingMentions_.begin() + (std::ptrdiff_t)index);
            hintActive_ = false;
            assertMentionStateLockstep();
            return;
        }
    }
    // Flushed — remove the visible row (the hint sits at/near the head).
    for (int row = 0; row < (int)rows_.size(); ++row) {
        if (rows_[(size_t)row]->rowKind() == RowKind::Hint) {
            beginRemoveRows(QModelIndex(), row, row);
            rows_.erase(rows_.begin() + row);
            // 02-05: ids_ stays in lockstep — a hint removal never
            // shifts anyone's identity.
            ids_.erase(ids_.begin() + row);
            rowPending_.erase(rowPending_.begin() + row);
            // 05-04: the hint was never a mention; its parallel entry goes too.
            rowMentions_.erase(rowMentions_.begin() + row);
            endRemoveRows();
            hintActive_ = false;
            assertMentionStateLockstep();
            return;
        }
    }
    hintActive_ = false;
    assertMentionStateLockstep();
}

void ChatMessageModel::assertGuiThread() const
{
    Q_ASSERT(QThread::currentThread() == QCoreApplication::instance()->thread());
}

} // namespace whisper
