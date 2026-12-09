#include "kick/KickMessageParser.h"

#include "util/JsonNumbers.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QJsonObject>
#include <QJsonValue>

#include <QDateTime>
#include <QDebug>
#include <QHash>
#include <QRegularExpression>
#include <QUrl>

#include <algorithm>
#include <cmath>

namespace whisper::kick {

namespace {

// The one event Phase 1 renders. The wire value carries PHP-namespace
// backslashes (JSON-decoded to single backslashes in the QString).
constexpr auto kChatMessageEvent = "App\\Events\\ChatMessageEvent";

// 02-02 event names, verbatim from kicksdk events.rs. GiftedSubscriptions
// arrives in BOTH spellings (the unprefixed form is what chatroom_<id>
// carries); StreamHostedEvent is the non-v2 duplicate of every raid.
constexpr auto kSubscriptionEvent = "App\\Events\\SubscriptionEvent";
constexpr auto kGiftedSubscriptionsEvent = "App\\Events\\GiftedSubscriptionsEvent";
constexpr auto kGiftedSubscriptionsPlain = "GiftedSubscriptionsEvent";
constexpr auto kStreamHostEvent = "App\\Events\\StreamHostEvent";
constexpr auto kStreamHostedEvent = "App\\Events\\StreamHostedEvent";

// 04-04 moderation-event names. The prefixed form is what the captured corpus
// carries; the plain form is tolerated for the same reason GiftedSubscriptions
// is (Kick has shipped both spellings on the live feed).
constexpr auto kMessageDeletedEvent = "App\\Events\\MessageDeletedEvent";
constexpr auto kMessageDeletedPlain = "MessageDeletedEvent";
constexpr auto kUserBannedEvent = "App\\Events\\UserBannedEvent";
constexpr auto kUserBannedPlain = "UserBannedEvent";

// 05-01 status-event names (STAT-01/STAT-02). Same prefixed/plain tolerance as
// the moderation pair above: Kick ships both spellings on the live feed.
constexpr auto kStreamerIsLiveEvent = "App\\Events\\StreamerIsLive";
constexpr auto kStreamerIsLivePlain = "StreamerIsLive";
constexpr auto kStopStreamBroadcastEvent = "App\\Events\\StopStreamBroadcast";
constexpr auto kStopStreamBroadcastPlain = "StopStreamBroadcast";

// Skip logging carries the event NAME only — never payload bytes. Payloads
// may contain chat content, and unlogged content is the D-17 default; this
// also keeps tokens and cookies structurally out of every parser log line.
void logSkip(const QString &eventName)
{
    qWarning() << "kick: skipping publication, event =" << eventName;
}

// Lenient descent: accept the full {"push":{...}} frame, the {"pub":{...}}
// object, or the pub.data event object itself — plan 03's transport decides
// which form to hand up, and the parser does not get to care.
QJsonObject eventObjectFrom(const QJsonObject &root)
{
    QJsonObject current = root;
    if (current.contains(QStringLiteral("push"))) {
        current = current.value(QStringLiteral("push")).toObject()
                        .value(QStringLiteral("pub")).toObject();
    }
    if (current.contains(QStringLiteral("pub"))) {
        current = current.value(QStringLiteral("pub")).toObject();
    }
    if (current.contains(QStringLiteral("data")) && !current.contains(QStringLiteral("event"))) {
        current = current.value(QStringLiteral("data")).toObject();
    }
    return current;
}

// Pattern 4 leniency: data is a JSON string containing JSON on the wire, but
// occasionally arrives already an object. Decode until it is an object,
// bounded at two passes so pathological input can never loop.
QJsonObject innerPayloadFrom(const QJsonObject &event)
{
    QJsonValue data = event.value(QStringLiteral("data"));
    for (int pass = 0; pass < 2 && !data.isObject(); ++pass) {
        if (!data.isString()) {
            return {};
        }
        const QJsonDocument decoded =
            QJsonDocument::fromJson(data.toString().toUtf8());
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

// created_at arrives as +00:00 (never Z in observed traffic) — accept both
// via Qt::ISODate and normalize to UTC so display code sees one form.
QDateTime timestampFrom(const QJsonObject &inner)
{
    const QDateTime parsed = QDateTime::fromString(
        inner.value(QStringLiteral("created_at")).toString(), Qt::ISODate);
    if (!parsed.isValid()) {
        return {};
    }
    return parsed.toUTC();
}

// Event integers arrive number-or-string on the wire (months, viewers) —
// never trust field types; accept both spellings, skip anything else.
std::optional<qint64> intFrom(const QJsonObject &inner, const char *key)
{
    return jsonInteger(inner.value(QLatin1String(key)));
}

// T-3-06: a badge image URL is untrusted wire data that crosses straight
// into QML's Image.source. Keep it ONLY for a well-formed https URL on
// the one host the live corpus proves serves badge PNGs; everything else
// becomes "" so the delegate renders text-only (no fabricated visual,
// no arbitrary remote load, and no auth cookie on the GET).
QString allowedBadgeImageUrl(const QString &raw)
{
    if (raw.isEmpty()) {
        return {};
    }
    const QUrl url(raw);
    if (!url.isValid() || url.scheme() != QLatin1String("https")) {
        return {};
    }
    if (url.host().compare(QLatin1String("ext.cdn.kick.com"), Qt::CaseInsensitive) != 0) {
        return {};
    }
    if (!url.userInfo().isEmpty()) { // no userinfo smuggling on an allowlisted host
        return {};
    }
    return raw;
}

// Legacy role badges carry only {type,text,count?}; the literal artwork lives
// in Kick's web client, not in the frame. Bundle those exact SVGs locally so
// QML can render the badge instead of falling back to the label. v2 entries
// still prefer their wire-provided, allowlisted image_url.
QString localBadgeImageUrl(const QString &type)
{
    static const QHash<QString, QString> assets = {
        {QStringLiteral("broadcaster"), QStringLiteral("qrc:/badges/broadcaster.svg")},
        {QStringLiteral("moderator"), QStringLiteral("qrc:/badges/moderator.svg")},
        {QStringLiteral("vip"), QStringLiteral("qrc:/badges/vip.svg")},
        {QStringLiteral("og"), QStringLiteral("qrc:/badges/og.svg")},
        {QStringLiteral("subscriber"), QStringLiteral("qrc:/badges/subscriber.svg")},
        {QStringLiteral("founder"), QStringLiteral("qrc:/badges/founder.svg")},
        {QStringLiteral("sub_gifter"), QStringLiteral("qrc:/badges/sub_gifter.svg")},
        {QStringLiteral("verified"), QStringLiteral("qrc:/badges/verified.svg")},
        {QStringLiteral("bot"), QStringLiteral("qrc:/badges/bot.svg")},
        {QStringLiteral("staff"), QStringLiteral("qrc:/badges/staff.svg")},
        {QStringLiteral("sidekick"), QStringLiteral("qrc:/badges/sidekick.svg")},
    };
    return assets.value(type.toCaseFolded());
}

} // namespace

// T-04-22: a positive id, number-or-string on the wire (KickRest::readId's
// leniency). Anything absent, non-numeric, or <= 0 is nullopt — never 0 as
// data, so the UI's `senderId > 0` gate can never be satisfied by a
// fabricated zero. Shared by the live and history seams (one reader).
std::optional<qint64> positiveIdFrom(const QJsonObject &object, const char *key)
{
    const std::optional<qint64> parsed =
        jsonInteger(object.value(QLatin1String(key)));
    if (!parsed || *parsed <= 0) {
        return std::nullopt;
    }
    return parsed;
}

// 261209-8si: the ONE reply-metadata decoder both wire seams share. The live
// feed sends `metadata` as an object; history sends it as a JSON string (the
// double-encode below). Decode until it is an object, bounded at two passes so
// pathological input can never loop (the parser seam's standing leniency,
// innerPayloadFrom's rule). Absent/non-decodable input degrades to an empty
// object — the lenient "not a reply" shape, never an error.
QJsonObject metadataFrom(const QJsonValue &value)
{
    QJsonValue data = value;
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

QVector<Message::Badge> parseBadges(const QJsonObject &senderIdentity)
{
    // Kick's web client MERGES the legacy role badges with badges_v2; it does
    // not choose one array. The old "non-empty legacy wins" rule threw away
    // every v2 image (level/collectible badges) whenever a user had a role
    // badge, and legacy role badges themselves carried no URL — so the UI
    // printed "Broadcaster"/"VIP"/"OG" as text. Preserve both, de-duplicate by
    // type/name, prefer a real v2 image over the local role artwork, then sort
    // by the wire's sort_order exactly as the web client does.
    const QJsonArray legacy = senderIdentity.value(QStringLiteral("badges")).toArray();
    const QJsonArray v2 = senderIdentity.value(QStringLiteral("badges_v2")).toArray();

    QVector<Message::Badge> badges;
    auto appendBadge = [&badges](Message::Badge badge) {
        if (badge.type.isEmpty()) {
            return;
        }
        if (badge.imageUrl.isEmpty()) {
            badge.imageUrl = localBadgeImageUrl(badge.type);
        }
        for (Message::Badge &existing : badges) {
            if (existing.type.compare(badge.type, Qt::CaseInsensitive) != 0) {
                continue;
            }
            // A wire image is authoritative (it may be channel-custom); the
            // bundled SVG is only the legacy fallback.
            if (badge.imageUrl.startsWith(QLatin1String("https://"))) {
                existing.imageUrl = badge.imageUrl;
            }
            if (!badge.text.isEmpty()) {
                existing.text = badge.text;
            }
            if (badge.count > 0) {
                existing.count = badge.count;
            }
            if (badge.sortOrder != 0) {
                existing.sortOrder = badge.sortOrder;
            }
            return;
        }
        badges.append(std::move(badge));
    };

    auto parseArray = [&appendBadge](const QJsonArray &source, bool usingV2) {
        for (const QJsonValue &entry : source) {
            Message::Badge badge;
            if (entry.isString()) {
                // The plain-name legacy entry: type and text are the same
                // string; the local artwork map supplies the image.
                badge.type = entry.toString();
                badge.text = badge.type;
            } else if (entry.isObject()) {
                const QJsonObject object = entry.toObject();
                if (usingV2) {
                    // Real v2 shape: name + image_url + metadata.level.
                    // The tolerated {type,text} v2 shape stays valid.
                    badge.type = object.value(QStringLiteral("name")).toString();
                    if (badge.type.isEmpty()) {
                        badge.type = object.value(QStringLiteral("type")).toString();
                    }
                    if (badge.type.isEmpty()) {
                        continue;
                    }
                    // `selected` is Kick's equipped flag. Real v2 entries
                    // always carry it; false means the user owns the badge but
                    // has not equipped it, so it must not render. The tolerated
                    // older {type,text} shape has no flag and stays lenient.
                    const QJsonValue selected = object.value(QStringLiteral("selected"));
                    if (selected.isBool() && !selected.toBool()) {
                        continue;
                    }
                    badge.text = object.value(QStringLiteral("text")).toString();
                    if (badge.type == QLatin1String("level")) {
                        const QJsonValue level = object.value(QStringLiteral("metadata"))
                                                      .toObject()
                                                      .value(QStringLiteral("level"));
                        if (level.isString()) {
                            badge.text = level.toString();
                        } else if (level.isDouble()) {
                            badge.text = QString::number(level.toInt());
                        }
                    }
                    badge.imageUrl = allowedBadgeImageUrl(
                        object.value(QStringLiteral("image_url")).toString());
                } else {
                    badge.type = object.value(QStringLiteral("type")).toString();
                    if (badge.type.isEmpty()) {
                        continue;
                    }
                    badge.text = object.value(QStringLiteral("text")).toString();
                    // The legacy subscriber badge's numeric count is the ONLY
                    // sub-months source on the wire. The v2 image path carries
                    // none and stays 0.
                    const QJsonValue count = object.value(QStringLiteral("count"));
                    if (count.isDouble()) {
                        badge.count = count.toInt();
                    } else if (count.isString()) {
                        badge.count = count.toString().toInt();
                    }
                }
                const QJsonValue order = object.value(QStringLiteral("sort_order"));
                if (order.isDouble()) {
                    badge.sortOrder = order.toInt();
                } else if (order.isString()) {
                    badge.sortOrder = order.toString().toInt();
                }
                if (badge.text.isEmpty()) {
                    badge.text = badge.type;
                }
            } else {
                continue; // numbers / nulls / anything else: not a badge
            }
            appendBadge(std::move(badge));
        }
    };

    parseArray(legacy, false);
    parseArray(v2, true);
    std::stable_sort(badges.begin(), badges.end(),
                     [](const Message::Badge &a, const Message::Badge &b) {
        return a.sortOrder < b.sortOrder;
    });
    return badges;
}

QVector<Message::Segment> splitSegments(const QString &content)
{
    // The one emote token pattern (ARCHITECTURE.md's [emote:<id>:<name>]
    // contract): digits only for the id, no ']' inside the name, no
    // recursion, no backtracking constructs — a pathological token stays
    // literal text, never a parse storm (T-02-26).
    static const QRegularExpression tokenPattern(
        QStringLiteral("\\[emote:(\\d+):([^\\]]+)\\]"));

    QVector<Message::Segment> segments;
    int cursor = 0;
    const int length = content.size();
    QRegularExpressionMatchIterator matches = tokenPattern.globalMatch(content);
    while (matches.hasNext()) {
        const QRegularExpressionMatch match = matches.next();
        const int start = match.capturedStart(0);
        if (start > cursor) {
            Message::Segment run;
            run.kind = Message::Segment::Kind::Text;
            run.text = content.mid(cursor, start - cursor);
            segments.append(std::move(run));
        }
        Message::Segment emote;
        emote.kind = Message::Segment::Kind::Emote;
        emote.emoteId = match.captured(1); // the numeric id, as text
        emote.text = match.captured(2);    // the emote name — Phase 3's alt text
        segments.append(std::move(emote));
        cursor = match.capturedEnd(0);
    }
    if (cursor < length) {
        // The tail after the last token — one merged Text run (adjacent
        // Text runs cannot exist by construction: the walk emits at most
        // one run per gap). Empty content never reaches here, so "" has
        // no segments at all.
        Message::Segment run;
        run.kind = Message::Segment::Kind::Text;
        run.text = content.mid(cursor);
        segments.append(std::move(run));
    }
    return segments;
}

std::optional<MessageFields> parseChatMessage(const QByteArray &publicationPayload)
{
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(publicationPayload, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        // Malformed JSON (truncated bytes, invalid UTF-8, empty): a skip,
        // never a crash, and never a log of the raw bytes.
        logSkip(QStringLiteral("<malformed>"));
        return std::nullopt;
    }

    const QJsonObject event = eventObjectFrom(document.object());
    const QString eventName = event.value(QStringLiteral("event")).toString();
    if (eventName != QLatin1String(kChatMessageEvent)) {
        // Unknown event names are expected forever — new types appear without
        // notice; log the NAME only and move on (PITFALLS.md:110).
        logSkip(eventName.isEmpty() ? QStringLiteral("<unnamed>") : eventName);
        return std::nullopt;
    }

    const QJsonObject inner = innerPayloadFrom(event);
    if (inner.isEmpty()) {
        logSkip(eventName);
        return std::nullopt;
    }

    MessageFields fields;

    // author: sender.username — empty means the payload is not a renderable
    // chat row; skip rather than invent one.
    const QJsonObject sender = inner.value(QStringLiteral("sender")).toObject();
    fields.author = sender.value(QStringLiteral("username")).toString();
    if (fields.author.isEmpty()) {
        logSkip(eventName);
        return std::nullopt;
    }

    // identity.color, verbatim — the luminance floor is a UI concern applied
    // where Message objects are built (plan 03), never here. An absent or
    // unparseable color stays invalid and the caller defaults it.
    const QJsonObject identity = sender.value(QStringLiteral("identity")).toObject();
    fields.rawIdentityColor = QColor(identity.value(QStringLiteral("color")).toString());

    // 04-04 (T-04-22): the moderation target rides from the wire. Absent or
    // non-positive stays nullopt — the one field a moderation action may
    // never invent.
    fields.senderUserId = positiveIdFrom(sender, "id");

    // content, verbatim: Phase 1 renders one plain text run; the
    // [emote:<id>:<name>] tokens inside it are Phase 2 parser work. A missing
    // content key is not a chat row — skip (an empty-string content is present
    // and parses).
    if (!inner.contains(QStringLiteral("content"))) {
        logSkip(eventName);
        return std::nullopt;
    }
    fields.displayText = inner.value(QStringLiteral("content")).toString();

    // 02-06: the parse-side badge/segment contract — data only, the
    // displayText above stays the verbatim content string. Both helpers
    // are the ONE badge parser and ONE segment splitter in the codebase
    // (the history seam reuses them, never a second walker).
    fields.badges = parseBadges(identity);
    fields.segments = splitSegments(fields.displayText);

    // Timestamps: +00:00 on the wire; both spellings normalize to UTC. A
    // chat row without a valid timestamp cannot render HH:MM — skip.
    fields.serverTimestamp = timestampFrom(inner);
    if (!fields.serverTimestamp.isValid()) {
        logSkip(eventName);
        return std::nullopt;
    }

    // id is best-effort (Phase 2 groundwork): captured when present, absent
    // parsing still succeeds.
    const QJsonValue id = inner.value(QStringLiteral("id"));
    if (id.isString()) {
        fields.messageId = id.toString();
    }

    // 02-04: reply threading, best-effort and lenient (T-02-16). The parent
    // id keys the source's ring lookup and names the DIRECT parent the author
    // replied to — metadata.original_message.id — never the thread ROOT
    // (thread_parent_id, which is the message that STARTED the chain: in a
    // 1→2→3 chain message 3's thread_parent_id is 1 while it actually replied
    // to 2). When the frame omits metadata.original_message.id (a metadata-less
    // reply) the root id is the best-effort fallback, preserving the lenient
    // contract and the test helper's shape. The metadata object carries the
    // in-band fallback copy for a parent that is not cached (verified on every
    // recorded reply frame: original_sender.username + original_message.content).
    // Non-replies arrive with thread_parent_id as an EMPTY string and no
    // original message — that stays "" here, which the source reads as "no
    // parent". A malformed shape (metadata not an object/string, missing keys)
    // degrades to "not a reply", never fails the row. The metadata keys carry
    // no payload into any log (T-02-17).
    const QJsonObject metadata = metadataFrom(inner.value(QStringLiteral("metadata")));
    const QJsonObject originalMessage =
        metadata.value(QStringLiteral("original_message")).toObject();
    fields.replyParentId = originalMessage.value(QStringLiteral("id")).toString();
    if (fields.replyParentId.isEmpty()) {
        fields.replyParentId = inner.value(QStringLiteral("thread_parent_id")).toString();
    }
    fields.replyAuthor = metadata.value(QStringLiteral("original_sender")).toObject()
                             .value(QStringLiteral("username")).toString();
    fields.replySnippet = originalMessage.value(QStringLiteral("content")).toString();
    // 261208-reply-emotes: the SAME splitter, so the reply header can paint the
    // parent's emotes. A plain-text snippet simply yields one Text run.
    fields.replySegments = splitSegments(fields.replySnippet);

    return fields;
}

PayloadKind classifyEventName(const QString &eventName)
{
    // Pure name map (kicksdk events.rs, verbatim). The dispatch point for
    // the live push arm — resolved BEFORE any row construction.
    if (eventName == QLatin1String(kChatMessageEvent)) {
        return PayloadKind::ChatMessage;
    }
    if (eventName == QLatin1String(kSubscriptionEvent)) {
        return PayloadKind::Sub;
    }
    // Both spellings — the unprefixed form is what chatroom_<id> carries,
    // and matching only the prefixed name is the documented BetterChat
    // gifted-sub outage (RESEARCH Pitfall P-6).
    if (eventName == QLatin1String(kGiftedSubscriptionsEvent)
        || eventName == QLatin1String(kGiftedSubscriptionsPlain)) {
        return PayloadKind::GiftedSub;
    }
    if (eventName == QLatin1String(kStreamHostEvent)) {
        return PayloadKind::Host;
    }
    // The non-v2 feed's repeat of every raid: a KNOWN duplicate, not an
    // unknown — classified as an explicit drop so only StreamHostEvent can
    // ever build a raid row (T-02-08).
    if (eventName == QLatin1String(kStreamHostedEvent)) {
        return PayloadKind::Hosted;
    }
    return PayloadKind::None;
}

PayloadKind classifyPublication(const QByteArray &publicationPayload)
{
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(publicationPayload, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        // Malformed bytes classify as None — the dispatching arm routes them
        // to the chat path, whose parser logs the skip exactly as Phase 1
        // did. Never a crash at the boundary (T-02-07).
        return PayloadKind::None;
    }
    const QJsonObject event = eventObjectFrom(document.object());
    return classifyEventName(event.value(QStringLiteral("event")).toString());
}

std::optional<EventFields> parseEvent(const QByteArray &publicationPayload)
{
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(publicationPayload, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        // Same discipline as parseChatMessage: a skip, never a crash, and
        // never a log of the raw bytes.
        logSkip(QStringLiteral("<malformed>"));
        return std::nullopt;
    }

    const QJsonObject event = eventObjectFrom(document.object());
    const QString eventName = event.value(QStringLiteral("event")).toString();
    const auto kind = classifyEventName(eventName);
    if (kind != PayloadKind::Sub && kind != PayloadKind::GiftedSub
        && kind != PayloadKind::Host) {
        // Out of scope here: chat rows build through parseChatMessage, the
        // duplicate host shape is a drop, and unknown names are silent
        // skips (D2-16) — the dispatching arm never calls us for those.
        logSkip(eventName.isEmpty() ? QStringLiteral("<unnamed>") : eventName);
        return std::nullopt;
    }

    const QJsonObject inner = innerPayloadFrom(event);
    if (inner.isEmpty()) {
        logSkip(eventName);
        return std::nullopt;
    }

    EventFields fields;

    // The actor is the one REQUIRED field (T-02-07): a payload without it
    // is not a renderable event row — skip, never invent one. Each kind
    // spells it differently on the wire.
    const char *actorKey = kind == PayloadKind::Sub       ? "username"
                          : kind == PayloadKind::GiftedSub ? "gifter_username"
                                                           : "host_username";
    fields.actor = inner.value(QLatin1String(actorKey)).toString();
    if (fields.actor.isEmpty()) {
        logSkip(eventName);
        return std::nullopt;
    }

    switch (kind) {
    case PayloadKind::Sub:
        // months is optional and degrades the copy, never the row
        // (number-or-string on the wire).
        fields.months = intFrom(inner, "months");
        break;
    case PayloadKind::GiftedSub: {
        // String entries only (kicksdk's filter_map): non-strings drop out
        // of the list, an absent key leaves it empty — the COPY builder
        // then drops the row, this parse stays honest about what arrived.
        const QJsonValue list = inner.value(QStringLiteral("gifted_usernames"));
        if (list.isArray()) {
            for (const QJsonValue &entry : list.toArray()) {
                if (entry.isString()) {
                    fields.recipients.append(entry.toString());
                }
            }
        }
        break;
    }
    case PayloadKind::Host:
        // Both clauses are optional; viewers arrives number-or-string, a
        // missing optional_message stays "" (never null in a plain struct).
        fields.viewers = intFrom(inner, "number_viewers");
        fields.message = inner.value(QStringLiteral("optional_message")).toString();
        break;
    default:
        break;
    }

    return fields;
}

std::optional<EventCopy> eventCopy(PayloadKind kind, const EventFields &fields)
{
    // The D2-14 dispatch: kind → copy builder. nullopt only for the empty
    // gift list — sub and host copy always exist once the actor parsed.
    switch (kind) {
    case PayloadKind::Sub:
        return buildSubCopy(fields.actor, fields.months);
    case PayloadKind::GiftedSub:
        return buildGiftedSubCopy(fields.actor, fields.recipients);
    case PayloadKind::Host:
        return buildHostCopy(fields.actor, fields.viewers, fields.message);
    default:
        return std::nullopt;
    }
}

std::optional<EventCopy> buildSubCopy(const QString &username, std::optional<qint64> months)
{
    // D2-14: "{username} subscribed"; months >= 2 appends
    // "— {months} months". The em dash is built with QString::fromUtf16
    // (Phase 1 MinGW narrow-charset rule).
    EventCopy copy{username, QStringLiteral("subscribed")};
    if (months.has_value() && *months >= 2) {
        copy.text += QString::fromUtf16(u" — ") + QString::number(*months)
                   + QStringLiteral(" months");
    }
    return copy;
}

std::optional<EventCopy> buildGiftedSubCopy(const QString &gifter, const QStringList &recipients)
{
    // D2-14: one recipient names them; two or more count. An empty list is
    // the ONE copy-level drop — no row exists to degrade into.
    if (recipients.isEmpty()) {
        return std::nullopt;
    }
    if (recipients.size() == 1) {
        return EventCopy{gifter, QStringLiteral("gifted a sub to ") + recipients.first()};
    }
    return EventCopy{gifter, QStringLiteral("gifted ") + QString::number(recipients.size())
                          + QStringLiteral(" subs")};
}

std::optional<EventCopy> buildHostCopy(const QString &host, std::optional<qint64> viewers,
                                       const QString &optionalMessage)
{
    // D2-15: the copy says "raided" — the wire word "host" stays in
    // EventKind, and only the kind stays honest to the feed name. Viewers
    // absent drops the clause; a non-empty message appends "— {message}"
    // (the em dash is built with QString::fromUtf16, Phase 1 MinGW rule).
    EventCopy copy{host, QStringLiteral("raided")};
    if (viewers.has_value()) {
        copy.text += QStringLiteral(" with ") + QString::number(*viewers)
                   + QStringLiteral(" viewers");
    }
    if (!optionalMessage.isEmpty()) {
        copy.text += QString::fromUtf16(u" — ") + optionalMessage;
    }
    return copy;
}

// ── 04-04: moderation events ─────────────────────────────────────────────

namespace {

QString eventNameFrom(const QJsonObject &event)
{
    return event.value(QStringLiteral("event")).toString();
}

} // namespace

std::optional<DeletedEvent> parseMessageDeletedEvent(const QByteArray &publicationPayload)
{
    const QJsonDocument document = QJsonDocument::fromJson(publicationPayload);
    if (!document.isObject()) {
        return std::nullopt;
    }
    const QJsonObject event = eventObjectFrom(document.object());
    const QString name = eventNameFrom(event);
    if (name != QLatin1String(kMessageDeletedEvent)
        && name != QLatin1String(kMessageDeletedPlain)) {
        return std::nullopt;
    }
    const QJsonObject inner = innerPayloadFrom(event);
    // The row to remove is data.message.id — never data.id (the event's own
    // id), which would remove nothing and silently lie about confirmation.
    const QString messageId = inner.value(QStringLiteral("message"))
                                  .toObject()
                                  .value(QStringLiteral("id"))
                                  .toString();
    if (messageId.isEmpty()) {
        logSkip(name);
        return std::nullopt;
    }
    DeletedEvent deleted;
    deleted.messageId = messageId;
    return deleted;
}

std::optional<BannedEvent> parseUserBannedEvent(const QByteArray &publicationPayload)
{
    const QJsonDocument document = QJsonDocument::fromJson(publicationPayload);
    if (!document.isObject()) {
        return std::nullopt;
    }
    const QJsonObject event = eventObjectFrom(document.object());
    const QString name = eventNameFrom(event);
    if (name != QLatin1String(kUserBannedEvent)
        && name != QLatin1String(kUserBannedPlain)) {
        return std::nullopt;
    }
    const QJsonObject inner = innerPayloadFrom(event);

    const QJsonObject user = inner.value(QStringLiteral("user")).toObject();
    const QJsonObject actor = inner.value(QStringLiteral("banned_by")).toObject();

    BannedEvent banned;
    banned.userId = positiveIdFrom(user, "id").value_or(0);
    banned.username = user.value(QStringLiteral("username")).toString();
    if (banned.username.isEmpty()) {
        banned.username = user.value(QStringLiteral("slug")).toString();
    }
    // banned_by.id is 0 on the automod path (the capture proves it) — 0 is
    // NOT resolved as an id, and the username is the only name available.
    banned.actorId = positiveIdFrom(actor, "id").value_or(0);
    banned.actorUsername = actor.value(QStringLiteral("username")).toString();
    banned.permanent = inner.value(QStringLiteral("permanent")).toBool(false);
    banned.durationMinutes = intFrom(inner, "duration").value_or(0);

    const QString expiresRaw = inner.value(QStringLiteral("expires_at")).toString();
    if (!expiresRaw.isEmpty()) {
        const QDateTime parsed = QDateTime::fromString(expiresRaw, Qt::ISODate);
        if (parsed.isValid()) {
            banned.expiresAt = parsed.toUTC();
        }
    }

    // Without a target name there is no honest notice to render — this is a
    // skip, not a crash (the parse-skip discipline, T-02-09).
    if (banned.username.isEmpty()) {
        logSkip(name);
        return std::nullopt;
    }
    return banned;
}

QString buildBanNotice(const BannedEvent &event)
{
    // The actor is the banned_by username; when the wire omits it entirely a
    // neutral "a moderator" keeps the sentence grammatical without inventing
    // an identity. banned_by.id is never used to resolve a profile here.
    QString actor = event.actorUsername;
    if (actor.isEmpty()) {
        actor = QStringLiteral("a moderator");
    }
    // expiresAt is ABSOLUTE: render its local wall-clock date directly. It is
    // never passed through humanizeDuration, which takes a millisecond span.
    if (event.expiresAt.has_value()) {
        const QString local =
            event.expiresAt->toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm"));
        return event.username + QStringLiteral(" was timed out until ") + local
             + QStringLiteral(" by ") + actor;
    }
    if (event.permanent) {
        return event.username + QStringLiteral(" was banned by ") + actor;
    }
    return event.username + QStringLiteral(" was timed out by ") + actor;
}

// ── 05-01: channel status publications (STAT-01/STAT-02) ─────────────────
std::optional<StatusEvent> parseStatusEvent(const QByteArray &publicationPayload)
{
    const QJsonDocument document = QJsonDocument::fromJson(publicationPayload);
    if (!document.isObject()) {
        return std::nullopt;
    }
    const QJsonObject event = eventObjectFrom(document.object());
    const QString name = eventNameFrom(event);
    const bool isLive = name == QLatin1String(kStreamerIsLiveEvent)
        || name == QLatin1String(kStreamerIsLivePlain);
    const bool isStop = name == QLatin1String(kStopStreamBroadcastEvent)
        || name == QLatin1String(kStopStreamBroadcastPlain);
    if (!isLive && !isStop) {
        return std::nullopt; // unrelated publication — the D2-16 no-op rule
    }

    StatusEvent status;
    status.live = isLive;
    if (isStop) {
        // The recorded StopStreamBroadcast carries nothing but "it stopped":
        // no title to keep and no count to trust.
        return status;
    }

    const QJsonObject inner = innerPayloadFrom(event);
    const QJsonValue livestreamValue = inner.value(QStringLiteral("livestream"));
    if (!livestreamValue.isObject()) {
        logSkip(name); // Live without its livestream object is malformed
        return std::nullopt;
    }
    const QJsonObject livestream = livestreamValue.toObject();
    status.title = livestream.value(QStringLiteral("session_title")).toString();

    // viewer_count is OPTIONAL and strictly non-negative/integral. A PRESENT
    // but malformed value rejects the whole publication rather than fabricating
    // a zero. A raid's number_viewers describes ANOTHER channel's audience and
    // is never read on this seam (T-05-01).
    const QJsonValue countValue = livestream.value(QStringLiteral("viewer_count"));
    if (!countValue.isUndefined() && !countValue.isNull()) {
        bool ok = false;
        qint64 parsed = 0;
        if (countValue.isDouble()) {
            const double raw = countValue.toDouble();
            // Integral, finite, non-negative, and exactly representable — the
            // 2^53 bound keeps the double→qint64 cast honest.
            if (std::isfinite(raw) && raw >= 0.0 && raw == std::floor(raw)
                && raw <= 9007199254740992.0) {
                parsed = static_cast<qint64>(raw);
                ok = true;
            }
        } else if (countValue.isString()) {
            const QString text = countValue.toString().trimmed();
            if (!text.isEmpty()) {
                bool stringOk = false;
                const qint64 value = text.toLongLong(&stringOk);
                if (stringOk && value >= 0) {
                    parsed = value;
                    ok = true;
                }
            }
        }
        if (!ok) {
            logSkip(name);
            return std::nullopt;
        }
        status.viewers = parsed;
    }
    return status;
}

} // namespace whisper::kick
