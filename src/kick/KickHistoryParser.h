#pragma once

// The history-page parser (02-03): bytes from GET
// kick.com/api/v2/channels/{channel_id}/messages to plain structs — the
// second wire shape inside kick/. Every raw QJson read stays in this seam
// (the isolation rule); the source builds rows, nothing more.
//
// Wire facts this parser encodes (RESEARCH Verified Wire Contract §4/§5,
// live-probed 2026-11-21):
//   - data.messages is NEWEST-FIRST on the wire → sorted ascending here,
//     ties keeping the wire order (kicksdk's parse_history rule).
//   - metadata is a JSON *string* on this endpoint (an object on the live
//     feed) — decoded a second time, bounded.
//   - the reply parent id lives at metadata.original_message.id — the
//     history body has NO thread_parent_id field.
//   - an empty messages array with a null cursor is a VALID empty result
//     (verified: channel 11623026), never an error.
//   - data.pinned_message is an object {message, finish_at, pinned_by,
//     duration} when a pin exists, null for most channels; its message's
//     metadata is an OBJECT (unlike messages[].metadata).

#include "chat/Message.h"
#include "kick/KickTypes.h"

#include <QColor>
#include <QDateTime>
#include <QString>
#include <QVector>

#include <expected>
#include <optional>
#include <vector>

namespace whisper::kick {

// One backfilled chat row — the history-endpoint twin of MessageFields.
// rawIdentityColor is UN-floored (the floor applies where Message objects
// are built); displayText is verbatim content; replyParentId is "" for a
// plain row. A row missing a required field (author, valid created_at,
// present content) SKIPS — never fails the body (T-02-11).
struct HistoryMessage {
    QString author;                    // sender.username
    QColor rawIdentityColor;           // sender.identity.color, verbatim (may be invalid)
    QString displayText;               // content, verbatim
    QDateTime createdAt;               // created_at, normalized UTC (+00:00 and Z both accepted)
    std::optional<QString> messageId; // wire id — the backfill dedupe key
    QString replyParentId;            // metadata.original_message.id ("" when not a reply)
    // 02-04 Task 2: the in-band fallback pair — the same role as the
    // feed path's metadata fields, read from the DECODED metadata string
    // (this endpoint's one shape difference). Lenient (T-02-16): a
    // malformed shape degrades to "not a reply", never fails the row;
    // the decoded keys never reach a log (T-02-17).
    QString replyAuthor;  // decoded metadata.original_sender.username (in-band fallback)
    QString replySnippet; // decoded metadata.original_message.content (in-band fallback)
    // 02-06 Task 2: the parity fields — populated by the SAME helpers the
    // live seam uses (KickMessageParser's parseBadges and splitSegments:
    // exactly one badge parser and one segment splitter in the codebase,
    // never a second walker). displayText above stays the verbatim
    // content string.
    QVector<Message::Badge> badges;      // sender.identity.badges (empty when absent/empty)
    QVector<Message::Segment> segments;  // content split on [emote:<id>:<name>] tokens
    // 04-04: the moderation target — sender.id, same leniency as the live
    // seam (absent or <= 0 stays nullopt). Appended LAST so a history row is
    // as actionable as a live one; without it history rows would lose their
    // target and the card would act on nobody (T-04-22).
    std::optional<qint64> senderUserId;
    // 261208-reply-emotes: the decoded parent snippet split by the shared
    // splitter — the same reply-header contract the live feed carries.
    QVector<Message::Segment> replySegments;
};

// The banner payload a history body can carry. author is "" when the wire
// offers no pinner — the banner copy renders "Pinned: {content}" for that
// (D2-13). Both pinner spellings are accepted (pinned_by is the history
// form; pinnedBy is the live-feed form — one reader, RESEARCH Pattern 4).
struct PinnedInfo {
    QString text;   // pinned_message.message.content
    QString author; // pinned_by.username ("" when absent)
};

// One parsed page: rows ASCENDING by created_at, plus the optional pin.
// rows.empty() is a valid success (the empty channel).
struct HistoryPage {
    std::vector<HistoryMessage> rows;
    std::optional<PinnedInfo> pin;
};

// fetchHistory's failure vocabulary: reason + status + detail, the D-09
// shape's history twin. History is an enhancement (D2-12) — the caller
// maps EVERY error to the same silent live-only degradation, so the
// vocabulary exists for logs and fixtures, never for an error panel.
struct HistoryError {
    FailureReason reason;
    int httpStatus = 0;
    QString detail;
};
using HistoryResult = std::expected<HistoryPage, HistoryError>;

// Parse one history-page body. Pure, stateless, GUI-thread-safe.
// nullopt = the body is not a parseable page (the caller degrades to
// live-only, never an error, D2-12). A value = a valid page — zero rows
// included. Skip logs carry status only, never payload bytes (T-02-12).
[[nodiscard]] std::optional<HistoryPage> parseHistoryBody(const QByteArray &body);

// 04-05 (G-04-5): the send-verification lookup. The wire id the send POST
// returned is the same id a readable history row carries, so an expired send
// is proven by an EXACT id match — never by text or timestamps, which cannot
// tell two identical bodies in one burst apart. First occurrence wins (a
// duplicate id in one page is the same message). Pure and stateless; the
// returned pointer is owned by `page`.
[[nodiscard]] const HistoryMessage *findHistoryRowById(const HistoryPage &page,
                                                       const QString &messageId);

} // namespace whisper::kick
