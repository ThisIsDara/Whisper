#pragma once

#include <QColor>
#include <QDateTime>
#include <QString>
#include <QTime>
#include <QVector>

#include <memory>
#include <optional>

namespace whisper {

// Row kinds the model exposes to delegates (roleName "rowKind").
// Message = chat line; System = gap / sustained-loss event row; Hint = the
// quiet-channel placeholder row; Event = a Kick event row (02-02) —
// subscription / gifted-sub / host(raid).
enum class RowKind {
    Message,
    System,
    Hint,
    Event,
};

// Event row categories (02-02), parallel to RowKind: which wire event class
// a RowKind::Event row renders. "Host" keeps the WIRE word (StreamHostEvent)
// — the copy says "raided" (D2-15); only the kind stays honest to the feed
// name.
enum class EventKind {
    None,
    Sub,
    GiftedSub,
    Host,
};

// Where a Message row came from (02-01 Task 3, D2-05): Live = streamed in
// real time (counts toward the unread badge); History = backlog replay
// (already-seen content — never counts). System and Hint rows are excluded
// by row kind regardless of provenance.
enum class Provenance {
    Live,
    History,
};

// Shared bounded-memory cap for the Channel ring and the ChatMessageModel —
// memory stays bounded no matter the input rate (T-01-06).
inline constexpr int kMessageBufferCap = 1000;

// Immutable chat value type. Copy AND move are deleted; the only ownership
// form is std::shared_ptr<const Message>. Timestamps ("HH:MM") are computed
// in C++ at construction — never formatted in QML.
class Message
{
public:
    // 02-06: one ordered content run. Text covers everything between
    // emote tokens (adjacent runs merged by construction — the splitter
    // emits at most one Text run per gap); Emote carries the numeric id
    // and the NAME only — image URL construction and decoding stay in
    // Phase 3 (REND-01), never here.
    struct Segment {
        enum class Kind { Text, Emote };
        // 03-03 Task 2 (LOCKED DECISION 1): additive source tag. Appended
        // LAST so every existing 3-field aggregate initializer keeps its
        // meaning and plans 01/02 continue to compile unchanged.
        enum class Source { KickNative, SevenTV };
        Kind kind = Kind::Text;
        QString text;    // the run's bytes (Text) or the emote name (Emote)
        QString emoteId; // native id or 7TV ULID (Emote runs only; "" for Text)
        Source source = Source::KickNative;
        // Appended last so every existing 3/4-field aggregate initializer keeps
        // its meaning. Set only for catalog-resolved runs; the QML delegate uses
        // it to decide whether an image needs the animation-frame suffix.
        bool animated = false;
    };

    // 02-04: a reply row's parent context, resolved ONCE at row-build
    // time by the owning source (RESEARCH Pattern 6: ring hit, in-band
    // copy, empty) and carried immutably — delegates only render it,
    // never re-resolve. replyColor is the parent's ALREADY-FLOORED
    // identity color on a cache hit (the floor is never recomputed
    // downstream, T-02-18) and INVALID on the in-band fallback — the
    // one-bit signal QML reads (color.valid) to paint the fallback
    // username muted, with no second flag. An empty author means the
    // dual miss: no header at all.
    struct ReplyContext {
        QString author;  // parent author (hit) or in-band original sender
        QString snippet; // bounded snippet of the parent / original content
        QColor color;    // parent's pre-floored identity color; invalid = muted fallback
        // 05-04 (D5-10): the parent's immutable wire id, appended AFTER color
        // so every existing {author, snippet, color} aggregate initializer
        // keeps its meaning. Carried so a reply to one of the signed-in
        // user's own confirmed sends is a mention even when the parent
        // author was never resolved (a dual miss).
        QString id = {};
        // 261208-reply-emotes: the parent snippet split into text/emote runs
        // by the SAME splitter the body uses. The delegate renders the parent's
        // emotes as pictures instead of the raw [emote:<id>:<name>] token.
        // Appended after every existing field so old initializers keep meaning.
        QVector<Segment> segments = {};
    };

    // 02-06: a sender badge, parsed from sender.identity.badges (with
    // badges_v2 tolerated when the badges key is absent). Data only —
    // Phase 2 renders none of it, and Phase 3 renders the text as PLAIN
    // text from the parsed pair (T-02-25).
    // 03-02: imageUrl is additive. v2 entries carry an allowlisted remote
    // image_url; legacy role badges carry only {type,text,count?}, so the
    // parser fills those from the bundled literal Kick SVG artwork.
    struct Badge {
        QString type;
        QString text;
        QString imageUrl; // allowlisted v2 URL, or qrc:/badges/<type>.svg
        // 04-04: the legacy subscriber badge's month count (0 when the wire
        // carries none — the v2 image path never does). Appended per the
        // file's additive-field rule, so existing aggregate initializers keep
        // their meaning.
        int count = 0;
        // 04-06: wire sort_order, used to merge legacy + v2 in Kick's order.
        int sortOrder = 0;
    };

    static std::shared_ptr<const Message> chat(QString author, QColor identityColor,
                                               QString displayText)
    {
        return chat(std::move(author), std::move(identityColor), std::move(displayText),
                    Provenance::Live, std::nullopt);
    }

    // The Provenance overload (02-01 Task 3): a History row is backlog
    // replay and never counts toward unread badges.
    static std::shared_ptr<const Message> chat(QString author, QColor identityColor,
                                               QString displayText, Provenance provenance)
    {
        return chat(std::move(author), std::move(identityColor), std::move(displayText),
                    provenance, std::nullopt);
    }

    // 02-03: live rows carry the wire id — one identity space with
    // history rows, which the backfill's dedupe keys on (RESEARCH
    // Pattern 3), and which plan 04's reply index and plan 05's anchor
    // land on next.
    static std::shared_ptr<const Message> chat(QString author, QColor identityColor,
                                               QString displayText, Provenance provenance,
                                               std::optional<QString> messageId)
    {
        return chat(std::move(author), std::move(identityColor), std::move(displayText),
                    provenance, std::move(messageId), ReplyContext{});
    }

    // 02-04: the reply overload. ReplyContext is resolved by the OWNING
    // SOURCE at row-build time (ring hit, in-band copy, empty third —
    // RESEARCH Pattern 6) and rides immutably; delegates only render it,
    // never re-resolve.
    static std::shared_ptr<const Message> chat(QString author, QColor identityColor,
                                                QString displayText, Provenance provenance,
                                                std::optional<QString> messageId,
                                                ReplyContext reply)
    {
        return chat(std::move(author), std::move(identityColor), std::move(displayText),
                    provenance, std::move(messageId), std::move(reply), {}, {});
    }

    // 02-06: the badge/segment overload — Phase 3's render contract as
    // DATA. displayText stays the verbatim content string (Phase 2
    // rendering is unchanged until Phase 3 renders segments into images);
    // badges and segments ride as additive trailing arguments so every
    // earlier call site keeps compiling.
    static std::shared_ptr<const Message> chat(QString author, QColor identityColor,
                                                QString displayText, Provenance provenance,
                                                std::optional<QString> messageId,
                                                ReplyContext reply, QVector<Badge> badges,
                                                QVector<Segment> segments,
                                                std::optional<qint64> senderUserId = std::nullopt)
    {
        return std::shared_ptr<const Message>(
            new Message(std::move(author), std::move(identityColor), std::move(displayText),
                        RowKind::Message, QString(), provenance, EventKind::None,
                        clockTimeText(), std::move(messageId), std::move(reply),
                        std::move(badges), std::move(segments), senderUserId));
    }

    // 02-03: the history factory. HH:MM is computed HERE from the SERVER
    // timestamp — converted to local time so a backfilled page reads on
    // the same clock the live rows do — never from the constructor clock
    // (the RESEARCH anti-pattern: every backlog row would read "now").
    // Provenance is always History: backlog never counts toward unread
    // (D2-05).
    static std::shared_ptr<const Message> history(QString author, QColor identityColor,
                                                   QString displayText,
                                                   const QDateTime &serverTimestampUtc,
                                                   std::optional<QString> messageId)
    {
        return history(std::move(author), std::move(identityColor), std::move(displayText),
                       serverTimestampUtc, std::move(messageId), ReplyContext{});
    }

    // 02-04: history replies resolve through the SAME dual-source path -
    // one resolution, one header contract; the two wire shapes differ
    // only in WHERE the parser reads the parent (feed: thread_parent_id;
    // history: the decoded metadata's original_message.id).
    static std::shared_ptr<const Message> history(QString author, QColor identityColor,
                                                   QString displayText,
                                                   const QDateTime &serverTimestampUtc,
                                                   std::optional<QString> messageId,
                                                   ReplyContext reply)
    {
        return history(std::move(author), std::move(identityColor), std::move(displayText),
                       serverTimestampUtc, std::move(messageId), std::move(reply), {}, {});
    }

    // 02-06: the history badge/segment overload — one contract, two wire
    // shapes (Task 2's parity: a history row carries the SAME badge
    // pairs and segment sequence its live twin does, so Phase 3 renders
    // either without re-parsing).
    static std::shared_ptr<const Message> history(QString author, QColor identityColor,
                                                   QString displayText,
                                                   const QDateTime &serverTimestampUtc,
                                                   std::optional<QString> messageId,
                                                   ReplyContext reply, QVector<Badge> badges,
                                                   QVector<Segment> segments,
                                                   std::optional<qint64> senderUserId = std::nullopt)
    {
        return std::shared_ptr<const Message>(
            new Message(std::move(author), std::move(identityColor), std::move(displayText),
                        RowKind::Message, QString(), Provenance::History, EventKind::None,
                        serverTimestampUtc.toLocalTime().time().toString(
                            QStringLiteral("HH:mm")),
                        std::move(messageId), std::move(reply), std::move(badges),
                        std::move(segments), senderUserId));
    }

    static std::shared_ptr<const Message> system(QString systemText)
    {
        return std::shared_ptr<const Message>(
            new Message(QString(), QColor(), QString(), RowKind::System,
                        std::move(systemText), Provenance::Live, EventKind::None,
                        clockTimeText(), std::nullopt, ReplyContext{}, {}, {}));
    }

    static std::shared_ptr<const Message> hint(QString systemText)
    {
        return std::shared_ptr<const Message>(
            new Message(QString(), QColor(), QString(), RowKind::Hint,
                        std::move(systemText), Provenance::Live, EventKind::None,
                        clockTimeText(), std::nullopt, ReplyContext{}, {}, {}));
    }

    // A Kick event row (02-02): actor is the weight-600 run the delegate
    // renders in the CATEGORY color (events carry no identity color on the
    // wire — the caller passes the floored muted default so the role stays
    // populated), displayText is the rest of the D2-14 copy. Events arrive
    // live-only in this plan, so the factory fixes Provenance::Live.
    static std::shared_ptr<const Message> event(QString actor, QColor identityColor,
                                                QString displayText, EventKind eventKind)
    {
        return std::shared_ptr<const Message>(
            new Message(std::move(actor), std::move(identityColor), std::move(displayText),
                        RowKind::Event, QString(), Provenance::Live, eventKind,
                        clockTimeText(), std::nullopt, ReplyContext{}, {}, {}));
    }

    const QString &author() const { return author_; }
    const QColor &identityColor() const { return identityColor_; }
    const QString &displayText() const { return displayText_; }
    const QString &timeText() const { return timeText_; }
    RowKind rowKind() const { return rowKind_; }
    const QString &systemText() const { return systemText_; }
    Provenance provenance() const { return provenance_; }
    EventKind eventKind() const { return eventKind_; }
    // 02-03: the wire id, best-effort — the backfill dedupe keys on it;
    // plan 04's reply index and plan 05's anchor land on it next.
    const std::optional<QString> &messageId() const { return messageId_; }
    // 02-04: the reply header's whole data — author, bounded snippet, and
    // the parent's floored color (invalid on the in-band fallback: QML's
    // one-bit color.valid signal). All three stay empty/invalid on a
    // dual miss, which the delegate reads as "hide the header".
    const QString &replyAuthor() const { return replyAuthor_; }
    const QString &replySnippet() const { return replySnippet_; }
    // 261208-reply-emotes: the parent snippet's text/emote runs (empty when the
    // parent carried no parseable content). Render-only; never re-resolved.
    const QVector<Segment> &replySegments() const { return replySegments_; }
    const QColor &replyColor() const { return replyColor_; }
    // 05-04 (D5-10): the immutable parent wire id (empty when the row is not
    // a reply or the wire carried none). Read by the pure mention classifier
    // only; never a QML role.
    const QString &replyId() const { return replyId_; }
    // 02-06: parse-side groundwork for Phase 3's emote pipeline — badges
    // and ordered text/emote segments, built once at the parser seam.
    // Empty on every non-chat row; Phase 2 renders none of it.
    const QVector<Badge> &badges() const { return badges_; }
    const QVector<Segment> &segments() const { return segments_; }

    // 04-04: the moderation target, carried immutably from the wire. Absent
    // on every synthetic/system/hint row and on any row whose sender id the
    // wire did not supply — never zero-as-data (T-04-22).
    const std::optional<qint64> &senderUserId() const { return senderUserId_; }

private:
    static QString clockTimeText()
    {
        return QTime::currentTime().toString(QStringLiteral("HH:mm"));
    }

    // timeText arrives PREFORMATTED ("HH:mm"): the live factories pass the
    // constructor clock, the history factory the SERVER timestamp's own
    // minute mark — one ctor, two timestamp sources, never a clock read
    // buried in the row build (02-03).
    Message(QString author, QColor identityColor, QString displayText, RowKind rowKind,
            QString systemText, Provenance provenance, EventKind eventKind,
            QString timeText, std::optional<QString> messageId, ReplyContext reply,
            QVector<Badge> badges, QVector<Segment> segments,
            std::optional<qint64> senderUserId = std::nullopt)
        : author_(std::move(author))
        , identityColor_(std::move(identityColor))
        , displayText_(std::move(displayText))
        , timeText_(std::move(timeText))
        , rowKind_(rowKind)
        , systemText_(std::move(systemText))
        , provenance_(provenance)
        , eventKind_(eventKind)
        , messageId_(std::move(messageId))
        , replyAuthor_(std::move(reply.author))
        , replySnippet_(std::move(reply.snippet))
        , replySegments_(std::move(reply.segments))
        , replyColor_(reply.color)
        , replyId_(std::move(reply.id))
        , badges_(std::move(badges))
        , segments_(std::move(segments))
        , senderUserId_(senderUserId)
    {
    }

    // Immutable by construction — no copies, no moves.
    Message(const Message &) = delete;
    Message &operator=(const Message &) = delete;
    Message(Message &&) = delete;
    Message &operator=(Message &&) = delete;

    QString author_;
    QColor identityColor_; // pre-floored (ThemeController::floorIdentityColor) before insert
    QString displayText_;
    QString timeText_;
    RowKind rowKind_;
    QString systemText_;
    Provenance provenance_ = Provenance::Live;
    EventKind eventKind_ = EventKind::None;
    std::optional<QString> messageId_; // wire id — absent stays absent, never invented
    // 02-04: reply header context — resolved once at construction, read
    // only by the delegate's header line. replyColor_ invalid = the
    // in-band muted fallback (the QML one-bit signal).
    QString replyAuthor_;
    QString replySnippet_;
    QVector<Segment> replySegments_;
    QColor replyColor_;
    // 05-04: the immutable parent wire id — the reply-to-own-send mention arm.
    QString replyId_;
    // 02-06: badges and ordered segments — parser-built data for Phase 3
    // (empty on system/hint/event rows, which never carry sender data).
    QVector<Badge> badges_;
    QVector<Segment> segments_;
    // 04-04: the moderation target (absent when the wire supplied none).
    std::optional<qint64> senderUserId_;
};

} // namespace whisper
