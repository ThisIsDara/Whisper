#include "kick/KickHistoryParser.h"

#include "kick/KickMessageParser.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QJsonObject>
#include <QJsonValue>

#include <QDebug>

#include <algorithm>

namespace whisper::kick {

namespace {

// Skip logging carries status only — never payload bytes (T-02-12: a
// history body is chat content, and unlogged content is the standing
// default; this also keeps tokens structurally out of every parser log).
void logRowSkip()
{
    qWarning() << "kick: skipping malformed history row";
}

// metadata is a JSON *string* on the history endpoint (an object on the
// live feed) — decode until it is an object, bounded at two passes so
// pathological input can never loop (the parser seam's standing leniency,
// KickMessageParser.cpp's innerPayloadFrom rule).
QJsonObject metadataFrom(const QJsonValue &metadataValue)
{
    QJsonValue data = metadataValue;
    for (int pass = 0; pass < 2 && !data.isObject(); ++pass) {
        if (!data.isString()) {
            return {};
        }
        const QJsonDocument decoded = QJsonDocument::fromJson(data.toString().toUtf8());
        if (!decoded.isObject()) {
            return {};
        }
        data = QJsonValue(decoded.object());
    }
    if (!data.isObject()) {
        return {};
    }
    return data.toObject();
}

// created_at: +00:00 or Z, both accepted, normalized to UTC — the chat
// parser's standing timestampFrom rule (the history body was verified to
// carry the Z suffix; the live feed carries +00:00).
QDateTime timestampFrom(const QJsonObject &message)
{
    const QDateTime parsed = QDateTime::fromString(
        message.value(QStringLiteral("created_at")).toString(), Qt::ISODate);
    if (!parsed.isValid()) {
        return {};
    }
    return parsed.toUTC();
}

// The pin, from BOTH field spellings (RESEARCH Pattern 4 / Pitfall P-5):
// the history body writes pinned_by, the live feed writes pinnedBy — one
// reader accepts either so the banner's source never matters. A pin
// without renderable content is NOT a banner — absent, never a broken
// strip (the "malformed pin leaves the banner absent" must-have).
std::optional<PinnedInfo> pinFrom(const QJsonObject &data)
{
    const QJsonObject pin = data.value(QStringLiteral("pinned_message")).toObject();
    if (pin.isEmpty()) {
        return std::nullopt; // null / absent: most channels — no pin, no error
    }
    PinnedInfo info;
    info.text = pin.value(QStringLiteral("message")).toObject()
                    .value(QStringLiteral("content")).toString();
    if (info.text.isEmpty()) {
        return std::nullopt; // malformed pin: no banner, never a crash
    }
    const QJsonObject pinner = pin.contains(QStringLiteral("pinned_by"))
        ? pin.value(QStringLiteral("pinned_by")).toObject()
        : pin.value(QStringLiteral("pinnedBy")).toObject();
    info.author = pinner.value(QStringLiteral("username")).toString();
    return info;
}

} // namespace

std::optional<HistoryPage> parseHistoryBody(const QByteArray &body)
{
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        // Malformed bytes (truncated, invalid UTF-8, an HTML error page):
        // history degrades to live-only (D2-12) — the caller treats
        // nullopt as "no page", never an error panel, never a crash.
        qWarning() << "kick: history body unparseable — degrading to live-only";
        return std::nullopt;
    }

    const QJsonObject data = document.object().value(QStringLiteral("data")).toObject();

    // The verified shape requires a messages ARRAY (possibly empty — the
    // empty channel is messages:[] + cursor:null, a SUCCESS). A body
    // without the array is not the verified shape: nullopt, and the caller
    // degrades exactly as it would for any other unparseable answer.
    const QJsonValue messagesValue = data.value(QStringLiteral("messages"));
    if (!messagesValue.isArray()) {
        qWarning() << "kick: history body lacks the messages array";
        return std::nullopt;
    }

    HistoryPage page;

    // The wire is newest-first (verified) — collect, then sort ascending
    // by created_at, ties keeping the wire order (std::stable_sort,
    // kicksdk's "oldest first; ties keep Kick's order").
    const QJsonArray messages = messagesValue.toArray();
    page.rows.reserve(messages.size());
    for (const QJsonValue &messageValue : messages) {
        if (!messageValue.isObject()) {
            logRowSkip();
            continue;
        }
        const QJsonObject message = messageValue.toObject();

        HistoryMessage row;

        // author: sender.username — empty means the payload is not a
        // renderable chat row; skip rather than invent one.
        const QJsonObject sender = message.value(QStringLiteral("sender")).toObject();
        row.author = sender.value(QStringLiteral("username")).toString();

        row.createdAt = timestampFrom(message);

        const bool hasContent = message.contains(QStringLiteral("content"));

        if (row.author.isEmpty() || !row.createdAt.isValid() || !hasContent) {
            // One bad entry in the page is one lost row, never a lost
            // join (T-02-11: skip the row, keep the body).
            logRowSkip();
            continue;
        }
        row.displayText = message.value(QStringLiteral("content")).toString();

        // 04-04 (T-04-22): the moderation target — the SAME lenient reader the
        // live seam uses, so a history row is as actionable as a live one.
        row.senderUserId = positiveIdFrom(sender, "id");

        // identity.color, verbatim and UN-floored — the luminance floor
        // applies where Message objects are built, never here.
        const QJsonObject identity = sender.value(QStringLiteral("identity")).toObject();
        row.rawIdentityColor = QColor(identity.value(QStringLiteral("color")).toString());

        // 02-06 Task 2: parity through the SHARED helpers — the same
        // parseBadges and splitSegments the live seam uses (declared in
        // KickMessageParser.h), never a second walker: exactly one badge
        // parser and one segment splitter in the codebase. displayText
        // stays the verbatim content; the decoded reply metadata below
        // is untouched by both.
        row.badges = parseBadges(identity);
        row.segments = splitSegments(row.displayText);

        // id is best-effort, the live parser's exact rule: a string id is
        // captured, anything else stays absent.
        const QJsonValue id = message.value(QStringLiteral("id"));
        if (id.isString()) {
            row.messageId = id.toString();
        }

        // Reply context (02-04 Task 2): the history body has NO
        // thread_parent_id — everything lives in the double-decoded
        // metadata (RESEARCH Wire Contract §4). The parent id keys the
        // ring lookup; original_sender.username and
        // original_message.content are the muted in-band fallback for a
        // parent the ring does not hold — the SAME Message fields the
        // feed path uses, one resolution contract, two wire shapes.
        // Lenient (T-02-16): a malformed shape degrades to "not a
        // reply", never fails the row; the decoded keys never reach a
        // log (T-02-17).
        const QJsonObject metadata = metadataFrom(message.value(QStringLiteral("metadata")));
        const QJsonObject originalMessage =
            metadata.value(QStringLiteral("original_message")).toObject();
        row.replyParentId = originalMessage.value(QStringLiteral("id")).toString();
        row.replySnippet = originalMessage.value(QStringLiteral("content")).toString();
        row.replySegments = splitSegments(row.replySnippet);
        row.replyAuthor = metadata.value(QStringLiteral("original_sender")).toObject()
                              .value(QStringLiteral("username")).toString();

        page.rows.push_back(std::move(row));
    }

    // Newest-first on the wire → ascending for the append (Pitfall P-3's
    // ordering contract — the source appends in this order).
    std::stable_sort(page.rows.begin(), page.rows.end(),
                     [](const HistoryMessage &a, const HistoryMessage &b) {
                         return a.createdAt < b.createdAt;
                     });

    page.pin = pinFrom(data);
    return page;
}

// 04-05 (G-04-5): the send-verification lookup — exact wire-id match only.
const HistoryMessage *findHistoryRowById(const HistoryPage &page,
                                        const QString &messageId)
{
    if (messageId.isEmpty()) {
        return nullptr;
    }
    for (const HistoryMessage &row : page.rows) {
        if (row.messageId.has_value() && *row.messageId == messageId) {
            return &row;
        }
    }
    return nullptr;
}

} // namespace whisper::kick
