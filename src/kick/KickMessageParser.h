#pragma once

#include "chat/Message.h"

#include <QColor>
#include <QDateTime>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QStringList>
#include <QVector>

#include <optional>

namespace whisper::kick {

// Parser output — the kick-side twin of chat/Message's construction inputs.
// rawIdentityColor is UN-floored: the luminance floor is a UI concern applied
// where Message objects are built (KickChatSource, plan 03) — never here, so
// the parser stays free of ThemeController knowledge.
struct MessageFields {
    QString author;                    // sender.username
    QColor rawIdentityColor;          // sender.identity.color, verbatim (may be invalid — plan 03 defaults it)
    QString displayText;              // content, verbatim — Phase 1 renders one plain text run
    QDateTime serverTimestamp;        // created_at, normalized to UTC (+00:00 and Z both accepted)
    std::optional<QString> messageId; // wire id, best-effort (Phase 2 groundwork)
    // 02-04: reply threading (REND-04), best-effort. replyParentId keys
    // the source's ring lookup and names the DIRECT parent the author
    // replied to (metadata.original_message.id), never the thread ROOT
    // (thread_parent_id); the in-band pair is the muted fallback header
    // for a parent that is not cached (verified on every recorded reply
    // frame). All three stay empty for a plain message, and a malformed
    // reply shape degrades to exactly that — never fails the row (T-02-16).
    QString replyParentId;   // metadata.original_message.id, falling back to thread_parent_id ("" when not a reply)
    QString replyAuthor;     // metadata.original_sender.username (in-band fallback)
    QString replySnippet;    // metadata.original_message.content (in-band fallback)
    // 02-06: Phase 3's render contract as data — the parse-side
    // groundwork. displayText above stays the verbatim content string;
    // badges and segments ride ADDITIVELY and nothing in Phase 2 renders
    // them. Both are built by the shared helpers below — the token regex
    // and badge JSON are read only inside kick/ (key_links).
    // 03-02: coalesced from badges_v2 when badges is absent/present-but-empty;
    // {type,text,imageUrl} — imageUrl empty for legacy/text-only entries.
    QVector<Message::Badge> badges;
    QVector<Message::Segment> segments; // content split on [emote:<id>:<name>] tokens
    // 04-04: the sender's numeric id — the moderation target. Appended LAST
    // (the additive-field rule). It is the one field moderation may never
    // synthesise: absent or <= 0 stays nullopt (never 0-as-data), so an
    // unaddressable row cannot be mistaken for user 0 (T-04-22).
    std::optional<qint64> senderUserId;
    // 261208-reply-emotes: the in-band parent snippet split with the SAME
    // splitSegments pass the body uses, so a reply header renders the parent's
    // emotes as pictures. Empty for non-replies (and for a malformed shape).
    QVector<Message::Segment> replySegments;
};

// Publication classification (02-02): resolved BEFORE any row construction,
// so the duplicate host shape (StreamHostedEvent — the non-v2 feed's repeat
// of every raid) drops without ever building a second raid row (T-02-08).
// The enum lives in kick/ — nothing UI-side ever sees it.
enum class PayloadKind {
    None,        // unknown names — permanent, expected skips (D2-16)
    ChatMessage, // App\Events\ChatMessageEvent — the Phase 1 row
    Sub,         // App\Events\SubscriptionEvent
    GiftedSub,   // GiftedSubscriptionsEvent — BOTH spellings (Pitfall P-6)
    Host,        // App\Events\StreamHostEvent
    Hosted,      // App\Events\StreamHostedEvent — explicit duplicate drop
};

// Pure name map (kicksdk events.rs constants, verbatim). Both
// GiftedSubscriptionsEvent spellings classify identically — the unprefixed
// form is what Kick's own page binds on chatroom_<id>, and matching only the
// prefixed name is the documented BetterChat outage (RESEARCH P-6).
PayloadKind classifyEventName(const QString &eventName);

// Bytes-level classification with the same lenient envelope descent
// parseChatMessage accepts (the full {"push":{...}} frame, the pub object,
// or the pub.data event object). Malformed bytes classify as None — never
// a crash; the dispatching arm routes them to the chat path, which logs the
// name-only skip exactly as Phase 1 did.
PayloadKind classifyPublication(const QByteArray &publicationPayload);

// Event publication fields (02-02): plain data out, lenient at the boundary.
// months/viewers arrive number-or-string on the wire; recipients keeps only
// the string entries. Every field is optional EXCEPT the actor — a payload
// without an actor is not a renderable event row and drops (T-02-07).
struct EventFields {
    QString actor;                  // username / gifter_username / host_username
    std::optional<qint64> months;   // Sub: months
    QStringList recipients;         // GiftedSub: gifted_usernames (string entries only)
    std::optional<qint64> viewers;  // Host: number_viewers
    QString message;                // Host: optional_message ("" when absent)
};

// Parses one event publication (Sub / GiftedSub / Host — the three
// row-building kinds). Classifies internally, extracts by kind, returns
// plain structs only — raw QJson never leaves this seam. Malformed JSON, a
// missing actor, and out-of-scope kinds all SKIP: never an error, never a
// crash; skip logs carry the event NAME only (T-02-09).
std::optional<EventFields> parseEvent(const QByteArray &publicationPayload);

// D2-14 row copy: actor is the weight-600 run, text the primary run —
// actor + ' ' + text is the locked UI-SPEC string. nullopt means NO ROW
// (the empty gift list is the one copy-level drop).
struct EventCopy {
    QString actor;
    QString text;
};

// "{username} subscribed"; months >= 2 appends "— {months} months". The em
// dash is built with QString::fromUtf16 (Phase 1 MinGW rule).
std::optional<EventCopy> buildSubCopy(const QString &username, std::optional<qint64> months);

// "{gifter} gifted a sub to {recipient}" for one recipient; "{gifter}
// gifted {count} subs" for two or more. An empty recipient list is the one
// copy-level drop — no row exists to degrade into.
std::optional<EventCopy> buildGiftedSubCopy(const QString &gifter, const QStringList &recipients);

// "{host} raided with {viewers} viewers" (viewers absent drops the clause);
// a non-empty optional_message appends "— {message}". The copy says
// "raided" — the wire word "host" stays in EventKind (D2-15).
std::optional<EventCopy> buildHostCopy(const QString &host, std::optional<qint64> viewers,
                                       const QString &optionalMessage);

// The D2-14 dispatch: kind → copy builder. nullopt only for the empty gift
// list — sub and host copy always exist once the actor parsed, so the row
// exists exactly when this returns a value.
std::optional<EventCopy> eventCopy(PayloadKind kind, const EventFields &fields);

// 04-04 (T-04-22): the ONE lenient id reader both wire seams share — a
// positive id arrives number-or-string; absent, non-numeric, or <= 0 is
// nullopt (never 0-as-data). Lives here so the history parser reuses the
// exact same leniency instead of inventing a second reader.
[[nodiscard]] std::optional<qint64> positiveIdFrom(const QJsonObject &object, const char *key);

// 261209-8si: the ONE reply-metadata decoder both wire seams share. The live
// feed sends `metadata` as an object; the history endpoint sends it as a JSON
// *string* (double-encoded). Decode until it is an object, bounded at two
// passes so pathological input can never loop. Absent/non-decodable input is
// an empty object (the lenient "not a reply" degradation). Exported so the
// history parser reuses it instead of carrying a second copy.
[[nodiscard]] QJsonObject metadataFrom(const QJsonValue &value);

// ── 04-04: moderation events (MODR-01 confirmation) ──────────────────────
// Both arrive as ordinary publications on the same feed, classified as
// PayloadKind::None (no row of their own), and are claimed by name in the ONE
// dispatch site before any chat parse.

// App\Events\MessageDeletedEvent — data.message.id is the row to remove.
struct DeletedEvent
{
    QString messageId;
};
[[nodiscard]] std::optional<DeletedEvent> parseMessageDeletedEvent(
    const QByteArray &publicationPayload);

// App\Events\UserBannedEvent. `actorId` is 0 on the automod path (the capture
// proves banned_by.id can be 0); `actorUsername` is the only name available
// then. `expiresAt` is an ABSOLUTE UTC timestamp — never a millisecond span.
struct BannedEvent
{
    qint64 userId = 0;
    QString username;
    qint64 actorId = 0;
    QString actorUsername;
    bool permanent = false;
    qint64 durationMinutes = 0;
    std::optional<QDateTime> expiresAt;
};
[[nodiscard]] std::optional<BannedEvent> parseUserBannedEvent(
    const QByteArray &publicationPayload);

// The ONE system-row copy builder:
//   permanent            → "{username} was banned by {actor}"
//   timed with expiresAt → "{username} was timed out until {local time} by {actor}"
//   timed, no expiresAt  → "{username} was timed out by {actor}"
// expiresAt is rendered as an absolute local time (never the duration
// humaniser, which takes a millisecond span).
[[nodiscard]] QString buildBanNotice(const BannedEvent &event);

// ── 05-01 (STAT-01/STAT-02): channel status publications ─────────────────
// The channel feed (channel.{id}, already subscribed since Phase 1) carries
// exactly two status events. App\Events\StreamerIsLive is the only title
// carrier and may carry an OPTIONAL viewer count — the recorded corpus has
// zero viewer_count occurrences, so absence is the normal case, never an
// error. App\Events\StopStreamBroadcast carries nothing but "it stopped".
struct StatusEvent
{
    bool live = false;
    QString title;                    // Live: livestream.session_title ("" when absent)
    std::optional<qint64> viewers;    // Live: viewer_count ONLY; absent unless the wire carries it
};
[[nodiscard]] std::optional<StatusEvent> parseStatusEvent(
    const QByteArray &publicationPayload);

// Pure, stateless, GUI-thread-safe. Accepts one Centrifugo publication
// payload — leniently the full {"push":{...}} frame, the pub object, or the
// pub.data event object; every accepted form carries {"event", "data"}.
//
// Returns MessageFields for App\Events\ChatMessageEvent publications.
// Everything else is a SKIP (std::nullopt) — never an error, never a crash:
// unknown event names, malformed/truncated/non-UTF-8 JSON, and payloads
// missing the fields a chat row needs (author, timestamp, content) all skip.
// Skip log lines carry the event NAME only — never payload bytes (payloads
// may contain chat content, and unlogged content is the D-17 default).
std::optional<MessageFields> parseChatMessage(const QByteArray &publicationPayload);

// 02-06 Task 1 + 03-02 Task 1: the ONE badge parser (T-02-24: lenient and
// bounded — a badge entry requires a string type, everything else drops
// out). Declared here so the history seam reuses the same parse — exactly
// one badge parser in the codebase.
//
// SOURCE RULE (T-3-05, deterministic): `legacy.isEmpty() ? v2 : legacy`.
// A NON-EMPTY identity.badges array still wins. A PRESENT-BUT-EMPTY or
// absent badges array coalesces to identity.badges_v2.
//
// DEVIATION FROM A FROZEN PHASE 2 DECISION — recorded, never silent:
// .planning/STATE.md:141-143 locked "badges present-but-empty is an
// honest empty list, never a silent v2 substitution". Live wire evidence
// contradicts it: badges:[] appears in 153/175 captured chat messages
// while badges_v2 is populated in 175/175 (03-RESEARCH.md:109-111). The
// old rule rendered most real messages with zero badges, so 03-02's
// LOCKED DECISION 1 reverses it for this one case.
//
// Value shape: legacy {type,text}/string entries keep their old meaning
// with imageUrl empty. v2 entries take type from `name` (falling back to
// `type` for the 02-06 tolerated shape), text from `name` or
// metadata.level for level badges, and imageUrl ONLY after an https +
// ext.cdn.kick.com host allowlist (T-3-06). Everything else is text-only.
QVector<Message::Badge> parseBadges(const QJsonObject &senderIdentity);

// 02-06 Task 1: the ONE segment splitter. A single linear pass over the
// Kick emote token [emote:<digits>:<name>]: Text runs between matches
// (adjacent runs merged by construction), an Emote run carrying the
// numeric id and the name. A malformed or unterminated token stays
// literal text; empty content yields no segments. The regex is anchored
// and non-recursive (T-02-26) and never leaves kick/ — QML receives
// pre-built maps, never raw content parsing.
QVector<Message::Segment> splitSegments(const QString &content);

} // namespace whisper::kick
