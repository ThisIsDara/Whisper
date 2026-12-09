#pragma once

#include "chat/Message.h"

#include <QChar>
#include <QSet>
#include <QString>
#include <QStringView>

namespace whisper {

// 05-04 (D5-09): the mention identity is the signed-in Kick account — never a
// manual name field, never an alias. `signedIn` false means no alert is ever
// possible (a signed-out client has no identity to match), which is also why
// an empty display name can never match.
struct MentionIdentity {
    QString displayName;
    qint64 userId = 0;
    bool signedIn = false;
};

// 05-04 (D5-10): everything the one-time classifier needs. `ownMessageIds`
// is the session-lifetime set of wire ids from the signed-in user's OWN
// confirmed sends (no cap, no eviction — a reply to any of them is a mention
// until the source session tears down).
struct MentionContext {
    MentionIdentity identity;
    QSet<QString> ownMessageIds;
};

namespace mention_detail {

// D5-10: a word boundary is "not preceded/followed by a letter, digit or
// underscore". QChar::isLetterOrNumber() covers Unicode letters and digits;
// everything else (space, punctuation, start/end of text) is a boundary.
[[nodiscard]] inline bool isBoundary(QChar character)
{
    return !character.isLetterOrNumber() && character != QLatin1Char('_');
}

// Form 1: the display name as a whole word, CASE-SENSITIVE.
[[nodiscard]] inline bool containsWholeName(const QString &text, const QString &name)
{
    if (name.isEmpty() || text.size() < name.size()) {
        return false;
    }
    int from = 0;
    while (true) {
        const int at = text.indexOf(name, from, Qt::CaseSensitive);
        if (at < 0) {
            return false;
        }
        const bool beforeOk = at == 0
                              || (isBoundary(text.at(at - 1))
                                  && text.at(at - 1) != QLatin1Char('@'));
        const int after = at + name.size();
        const bool afterOk = after >= text.size() || isBoundary(text.at(after));
        if (beforeOk && afterOk) {
            return true;
        }
        from = at + 1;
    }
}

// Form 2: '@' + display name, CASE-INSENSITIVE. The '@' itself must start at a
// word boundary and must not follow another '@' — so "@@name" never matches.
[[nodiscard]] inline bool containsAtName(const QString &text, const QString &name)
{
    if (name.isEmpty()) {
        return false;
    }
    const QStringView view(text);
    for (int at = 0; at + 1 + name.size() <= text.size(); ++at) {
        if (text.at(at) != QLatin1Char('@')) {
            continue;
        }
        if (at > 0) {
            const QChar previous = text.at(at - 1);
            if (!isBoundary(previous) || previous == QLatin1Char('@')) {
                continue;
            }
        }
        const int start = at + 1;
        if (view.mid(start, name.size()).compare(QStringView(name), Qt::CaseInsensitive)
            != 0) {
            continue;
        }
        const int after = start + name.size();
        if (after < text.size() && !isBoundary(text.at(after))) {
            continue;
        }
        return true;
    }
    return false;
}

} // namespace mention_detail

// 05-04 (D5-10, D5-13, D5-17): the pure one-time classifier. Live-only gating
// (Provenance::Live) is the caller's job — the model enqueues this exactly
// once, at the insert boundary, and stores the boolean beside the row.
// Own messages never alert: the sender id is the primary exclusion, and the
// signed-in identity never matches itself by name either (a display name in
// your own message is not an alert).
[[nodiscard]] inline bool messageMentions(const Message &message,
                                          const MentionContext &context)
{
    if (message.rowKind() != RowKind::Message) {
        return false;
    }
    const MentionIdentity &identity = context.identity;
    if (!identity.signedIn || identity.displayName.isEmpty()) {
        return false;
    }
    // D5-10/D5-13: own messages never alert.
    if (message.senderUserId().has_value() && identity.userId > 0
        && *message.senderUserId() == identity.userId) {
        return false;
    }

    const QString &text = message.displayText();
    if (mention_detail::containsWholeName(text, identity.displayName)) {
        return true; // form 1
    }
    if (mention_detail::containsAtName(text, identity.displayName)) {
        return true; // form 2
    }

    // Form 3: a reply to one of ours. The parent AUTHOR arm is
    // case-insensitive; the parent ID arm is the immutable id carried by
    // ReplyContext and works even when the parent author was never resolved.
    if (!message.replyAuthor().isEmpty()
        && message.replyAuthor().compare(identity.displayName, Qt::CaseInsensitive)
               == 0) {
        return true;
    }
    if (!message.replyId().isEmpty() && context.ownMessageIds.contains(message.replyId())) {
        return true;
    }
    return false;
}

} // namespace whisper
