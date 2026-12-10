#include "BuildVersion.h"
#include "emotes/EmoteCatalog.h"
#include "emotes/EmoteRepository.h"

#include "util/ResponseSize.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QStringView>
#include <QUrl>

#include <algorithm>
#include <cmath>
#include <utility>

namespace whisper {

namespace {

// T-3-08: the ONLY image hosts Whisper will ever fetch, and the API host used
// by the three typed wrappers. Nothing outside this list may become a URL.
const QSet<QString> &imageHostAllowlist()
{
    static const QSet<QString> hosts{QStringLiteral("cdn.7tv.app"),
                                     QStringLiteral("files.kick.com"),
                                     QStringLiteral("ext.cdn.kick.com")};
    return hosts;
}

CatalogError error(CatalogErrorKind kind, const QString &detail, int status = 0)
{
    return CatalogError{kind, status, detail};
}

// Catalog endpoints answer with JSON: the 7TV global set is a few MB. A
// stalled endpoint must not hang the picker forever, and a body past the cap
// is dropped before the parser sees it (same policy as kick/KickRest).
constexpr qint64 kCatalogTimeoutMs = 15'000;
constexpr qint64 kMaxCatalogBytes = 32 * 1024 * 1024;

// JSON doubles are exact only to 2^53; an id past that is not trustworthy.
constexpr double kMaxExactJsonInteger = 9007199254740992.0;

// 03.5: an alias is a TOKEN, not a substring. "om" must never fire inside
// "somebody" — that inserted an emote mid-word. A boundary is enforced only on
// the side where the alias itself begins/ends with a word character, so
// punctuation aliases (":)", "c++") still match in running text.
bool isWordChar(QChar c)
{
    return c.isLetterOrNumber() || c == QLatin1Char('_');
}

bool tokenBounded(const QString &text, int position, const QString &alias)
{
    if (alias.isEmpty() || position < 0 || position + alias.size() > text.size()) {
        return false;
    }
    if (isWordChar(alias.front()) && position > 0
        && isWordChar(text.at(position - 1))) {
        return false;
    }
    const int end = position + alias.size();
    if (isWordChar(alias.back()) && end < text.size() && isWordChar(text.at(end))) {
        return false;
    }
    return true;
}

} // namespace

EmoteCatalog::EmoteCatalog(EmoteRepository *repository, QObject *parent)
    : QObject(parent), repository_(repository)
{
}

EmoteCatalog::~EmoteCatalog() = default;

QByteArray EmoteCatalog::userAgent()
{
    return QByteArray("Whisper/" WHISPER_VERSION_STRING);
}

std::optional<qint64> EmoteCatalog::parseExactUserId(const QJsonValue &value)
{
    if (value.isDouble()) {
        const double number = value.toDouble();
        if (!std::isfinite(number) || number < 1.0 || std::floor(number) != number
            || number > kMaxExactJsonInteger) {
            return std::nullopt;
        }
        return static_cast<qint64>(number);
    }
    if (value.isString()) {
        const QString text = value.toString();
        if (!EmoteRepository::isValidNativeId(text)) {
            return std::nullopt;
        }
        bool ok = false;
        const qint64 parsed = text.toLongLong(&ok);
        if (!ok || parsed < 1 || parsed > static_cast<qint64>(kMaxExactJsonInteger)) {
            return std::nullopt;
        }
        return parsed;
    }
    return std::nullopt;
}

ChannelIdResult EmoteCatalog::parseChannelBody(const QByteArray &body)
{
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        return std::unexpected(error(CatalogErrorKind::Parse,
                                     QStringLiteral("kick channel body is not a JSON object")));
    }

    const QJsonValue value = doc.object().value(QStringLiteral("user_id"));
    const std::optional<qint64> userId = parseExactUserId(value);
    if (userId.has_value()) {
        return QString::number(*userId);
    }
    if (value.isString()) {
        return std::unexpected(error(CatalogErrorKind::Parse,
                                     QStringLiteral("user_id is not numeric")));
    }
    if (value.isDouble()) {
        return std::unexpected(error(CatalogErrorKind::Parse,
                                     QStringLiteral("user_id is not a positive integer")));
    }
    return std::unexpected(error(CatalogErrorKind::Parse,
                                 QStringLiteral("user_id is missing")));
}

std::expected<QString, CatalogError> EmoteCatalog::normalizeHostUrl(
    const QString &rawHostUrl)
{
    if (rawHostUrl.isEmpty()) {
        return std::unexpected(error(CatalogErrorKind::Rejected,
                                     QStringLiteral("empty host url")));
    }

    QString candidate = rawHostUrl;
    // 7TV sends protocol-relative hosts; never treat them as local paths.
    if (candidate.startsWith(QLatin1String("//"))) {
        candidate.prepend(QLatin1String("https:"));
    }

    const QUrl url(candidate);
    if (!url.isValid() ||
        url.scheme().compare(QLatin1String("https"), Qt::CaseInsensitive) != 0) {
        return std::unexpected(error(CatalogErrorKind::Rejected,
                                     QStringLiteral("host url is not https")));
    }
    const QString host = url.host().toLower();
    if (!imageHostAllowlist().contains(host)) {
        return std::unexpected(error(CatalogErrorKind::Rejected,
                                     QStringLiteral("host is not allowlisted")));
    }
    return QStringLiteral("https://") + host + url.path();
}

std::expected<QString, CatalogError> EmoteCatalog::imageUrlFor(const CatalogEmote &emote,
                                                               bool animated)
{
    const QString file = animated ? emote.animatedFile : emote.staticFile;
    if (file.isEmpty()) {
        return std::unexpected(error(CatalogErrorKind::Rejected,
                                     QStringLiteral("emote has no usable file name")));
    }
    // A file name from remote JSON must never inject a path or a second URL.
    if (file.contains(QLatin1Char('/')) || file.contains(QLatin1Char('\\')) ||
        file.contains(QLatin1String("..")) ||
        file.startsWith(QLatin1Char('?'))) {
        return std::unexpected(error(CatalogErrorKind::Rejected,
                                     QStringLiteral("emote file name is unsafe")));
    }
    const auto host = normalizeHostUrl(emote.host);
    if (!host.has_value()) {
        return std::unexpected(host.error());
    }
    return *host + QLatin1Char('/') + file;
}

CatalogSetResult EmoteCatalog::parseEmoteSet(const QByteArray &body, const QString &setId)
{
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        return std::unexpected(error(CatalogErrorKind::Parse,
                                     QStringLiteral("emote-set body is not a JSON object")));
    }

    const QJsonObject root = doc.object();
    const QJsonValue emotesValue = root.value(QStringLiteral("emotes"));
    if (!emotesValue.isArray()) {
        return std::unexpected(error(CatalogErrorKind::Parse,
                                     QStringLiteral("emote-set body has no emotes[]")));
    }
    const QString resolvedSetId =
        setId.isEmpty() ? root.value(QStringLiteral("id")).toString() : setId;

    CatalogSet result;
    for (const QJsonValue &entry : emotesValue.toArray()) {
        if (!entry.isObject()) {
            continue;
        }
        const QJsonObject object = entry.toObject();

        // ActiveEmoteModel.id is a 7TV ULID — validate before it becomes a key.
        const QString id = object.value(QStringLiteral("id")).toString();
        if (!EmoteRepository::isValidSevenTvId(id)) {
            continue;
        }

        // Pitfall 4: ActiveEmoteModel.name is what the user types. data.name is
        // canonical/display only and must never be indexed for matching. The
        // original casing is kept as insertName — the composer inserts it.
        const QString insertName = object.value(QStringLiteral("name")).toString().trimmed();
        const QString alias = insertName.toLower();
        if (alias.isEmpty()) {
            continue;
        }

        const QJsonObject data = object.value(QStringLiteral("data")).toObject();
        const QJsonObject host = data.value(QStringLiteral("host")).toObject();
        const auto normalized = normalizeHostUrl(host.value(QStringLiteral("url")).toString());
        if (!normalized.has_value()) {
            continue;
        }

        QString animatedFile;
        QString staticFile;
        // 7TV serves WebP for every emote and qtimageformats decodes animated
        // WebP natively; AVIF/GIF are optional per-emote and AVIF has no Qt
        // image plugin, so never let one win just by being listed first.
        QString firstAnimated;
        QString firstStatic;
        for (const QJsonValue &fileValue : host.value(QStringLiteral("files")).toArray()) {
            if (!fileValue.isObject()) {
                continue;
            }
            const QJsonObject file = fileValue.toObject();
            const QString name = file.value(QStringLiteral("name")).toString();
            const QString staticName = file.value(QStringLiteral("static_name")).toString();
            if (firstAnimated.isEmpty()) {
                firstAnimated = name;
            }
            if (firstStatic.isEmpty()) {
                firstStatic = staticName;
            }
            if (animatedFile.isEmpty()
                && name.endsWith(QStringLiteral(".webp"), Qt::CaseInsensitive)) {
                animatedFile = name;
            }
            if (staticFile.isEmpty()
                && staticName.endsWith(QStringLiteral(".webp"), Qt::CaseInsensitive)) {
                staticFile = staticName;
            }
        }
        if (animatedFile.isEmpty()) {
            animatedFile = firstAnimated;
        }
        if (staticFile.isEmpty()) {
            staticFile = firstStatic;
        }
        // No usable file name means there is nothing safe to fetch.
        if (animatedFile.isEmpty() || animatedFile.contains(QLatin1Char('/'))) {
            continue;
        }

        CatalogEmote emote;
        emote.id = id;
        emote.alias = alias;
        emote.insertName = insertName;
        emote.displayName = data.value(QStringLiteral("name")).toString();
        emote.host = *normalized;
        emote.animatedFile = animatedFile;
        emote.staticFile = staticFile;
        emote.animated = data.value(QStringLiteral("animated")).toBool();
        emote.setId = resolvedSetId;
        result.append(std::move(emote));
    }
    return result;
}

void EmoteCatalog::resolveUserId(const QString &slug, ChannelIdCallback done)
{
    // T-3-11: a slug is routing data, not a path fragment. Reject anything
    // outside the literal channel-name alphabet before building the URL.
    static const QRegularExpression safeSlug(QStringLiteral("^[A-Za-z0-9_-]{1,64}$"));
    if (!safeSlug.match(slug).hasMatch()) {
        done(std::unexpected(error(CatalogErrorKind::Rejected,
                                   QStringLiteral("invalid channel slug"))));
        return;
    }
    const QUrl url(QStringLiteral("https://kick.com/api/v1/channels/") + slug);
    makeRequest(url, [this, done](QNetworkReply *reply) {
        ChannelIdResult result;
        if (reply->error() != QNetworkReply::NoError) {
            result = std::unexpected(error(CatalogErrorKind::Network,
                                           reply->errorString(),
                                           reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt()));
        } else {
            result = parseChannelBody(readBoundedBody(reply, kMaxCatalogBytes));
        }
        retireReply(reply);
        done(std::move(result));
    });
}

void EmoteCatalog::fetchChannelSet(const QString &userId, SetCallback done)
{
    if (!EmoteRepository::isValidNativeId(userId)) {
        done(std::unexpected(error(CatalogErrorKind::Rejected,
                                   QStringLiteral("invalid Kick user id"))));
        return;
    }
    const QUrl url(QStringLiteral("https://7tv.io/v3/users/KICK/") + userId);
    makeRequest(url, [this, done](QNetworkReply *reply) {
        CatalogSetResult result;
        if (reply->error() != QNetworkReply::NoError) {
            result = std::unexpected(error(CatalogErrorKind::Network,
                                           reply->errorString(),
                                           reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt()));
        } else {
            const QByteArray body = readBoundedBody(reply, kMaxCatalogBytes);
            // The channel response nests EmoteSetModel under "emote_set".
            QJsonParseError parseError;
            const QJsonDocument doc = QJsonDocument::fromJson(body, &parseError);
            if (parseError.error == QJsonParseError::NoError && doc.isObject() &&
                doc.object().contains(QStringLiteral("emote_set"))) {
                result = parseEmoteSet(QJsonDocument(doc.object()
                                           .value(QStringLiteral("emote_set")).toObject()).toJson());
            } else {
                result = parseEmoteSet(body);
            }
        }
        retireReply(reply);
        done(std::move(result));
    });
}

void EmoteCatalog::fetchGlobalSet(SetCallback done)
{
    const QUrl url(QStringLiteral("https://7tv.io/v3/emote-sets/global"));
    makeRequest(url, [this, done](QNetworkReply *reply) {
        CatalogSetResult result;
        if (reply->error() != QNetworkReply::NoError) {
            result = std::unexpected(error(CatalogErrorKind::Network,
                                           reply->errorString(),
                                           reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt()));
        } else {
            result = parseEmoteSet(readBoundedBody(reply, kMaxCatalogBytes));
        }
        retireReply(reply);
        done(std::move(result));
    });
}

void EmoteCatalog::fetchKickNativeSet(const QString &slug, NativeSetCallback done)
{
    // Same routing-data guard as resolveUserId: the slug is not a path fragment.
    static const QRegularExpression safeSlug(QStringLiteral("^[A-Za-z0-9_-]{1,64}$"));
    if (!safeSlug.match(slug).hasMatch()) {
        done(std::unexpected(error(CatalogErrorKind::Rejected,
                                   QStringLiteral("invalid channel slug"))));
        return;
    }
    const QUrl url(QStringLiteral("https://kick.com/emotes/") + slug);
    makeRequest(url, [this, done](QNetworkReply *reply) {
        NativeSetResult result;
        if (reply->error() != QNetworkReply::NoError) {
            result = std::unexpected(error(CatalogErrorKind::Network,
                                           reply->errorString(),
                                           reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt()));
        } else {
            result = parseKickEmoteGroups(readBoundedBody(reply, kMaxCatalogBytes));
        }
        retireReply(reply);
        done(std::move(result));
    });
}

NativeSetResult EmoteCatalog::parseKickEmoteGroups(const QByteArray &body)
{
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isArray()) {
        return std::unexpected(error(CatalogErrorKind::Parse,
                                     QStringLiteral("Kick emote body is not a JSON array")));
    }

    // Kick emote names are what a viewer types after ':'. Anything outside this
    // alphabet could never be matched by the composer's literal predicate (and
    // a space would split a token), so such a row is dropped rather than shown
    // as an unselectable cell.
    static const QRegularExpression safeName(QStringLiteral("^[A-Za-z0-9_-]{1,64}$"));

    NativeSet result;
    QSet<QString> seenIds;
    for (const QJsonValue &groupValue : doc.array()) {
        if (!groupValue.isObject()) {
            continue;
        }
        const QJsonArray emotes = groupValue.toObject().value(QStringLiteral("emotes")).toArray();
        for (const QJsonValue &emoteValue : emotes) {
            if (!emoteValue.isObject()) {
                continue;
            }
            const QJsonObject emote = emoteValue.toObject();

            // ids arrive as numbers (current site) or strings (older payloads).
            const QJsonValue idValue = emote.value(QStringLiteral("id"));
            const QString id = idValue.isString() ? idValue.toString()
                                                  : QString::number(idValue.toInteger());
            const QString name = emote.value(QStringLiteral("name")).toString();

            if (!EmoteRepository::isValidNativeId(id) || !safeName.match(name).hasMatch()) {
                continue;
            }
            if (seenIds.contains(id)) {
                continue;
            }
            seenIds.insert(id);
            result.append(NativeEmote{id, name});
        }
    }
    return result;
}

QNetworkReply *EmoteCatalog::makeRequest(const QUrl &url,
                                         std::function<void(QNetworkReply *)> done)
{
    if (!network_) {
        network_ = new QNetworkAccessManager(this);
    }
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::UserAgentHeader, userAgent());
    request.setTransferTimeout(kCatalogTimeoutMs);
    QNetworkReply *reply = network_->get(request);
    activeReplies_.insert(reply);
    guardResponseSize(reply, kMaxCatalogBytes);
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, done = std::move(done)]() {
                // close() disconnects and removes replies; an aborted reply
                // must never fire a callback into torn-down state.
                if (!activeReplies_.contains(reply)) {
                    return;
                }
                done(reply);
            });
    return reply;
}

void EmoteCatalog::retireReply(QNetworkReply *reply)
{
    if (!reply) {
        return;
    }
    activeReplies_.remove(reply);
    reply->deleteLater();
}

void EmoteCatalog::close()
{
    const QSet<QNetworkReply *> pending = activeReplies_;
    for (QNetworkReply *reply : pending) {
        if (!reply) {
            continue;
        }
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    activeReplies_.clear();
}

void EmoteCatalog::rebuildAliasIndex() const
{
    if (!repository_) {
        return;
    }
    const quint64 revision = repository_->catalogRevision();
    if (aliasIndexRevision_ == revision) {
        return;
    }

    // Count immediately before the one full-catalog read. From this point the
    // copy/sort work happens only on a changed active-7TV revision.
    ++aliasCatalogReadCount_;
    const CatalogSet emotes = repository_->allEmotes();
    QVector<Candidate> candidates;
    candidates.reserve(emotes.size());
    for (const CatalogEmote &emote : emotes) {
        if (!emote.alias.isEmpty()) {
            // exactName carries the emote's own casing for the strict
            // case-sensitive match: fall back to the lowercased alias so
            // fixture-built emotes (which carry no insertName) still compare.
            const QString exactName =
                emote.insertName.isEmpty() ? emote.alias : emote.insertName;
            candidates.append(Candidate{emote.alias, exactName, emote});
        }
    }

    // T-3-09/T-05-108: longest first, then lexical. Stable sorting preserves
    // allEmotes()'s channel-before-global order for equal aliases.
    std::stable_sort(candidates.begin(), candidates.end(),
                     [](const Candidate &a, const Candidate &b) {
                         if (a.alias.size() != b.alias.size()) {
                             return a.alias.size() > b.alias.size();
                         }
                         return a.alias < b.alias;
                     });

    // Pointers are published only after the candidate vector is final and
    // will remain untouched until the next revision rebuild.
    aliasBuckets_.clear();
    aliasCandidates_ = std::move(candidates);
    for (int i = 0; i < aliasCandidates_.size(); ++i) {
        const Candidate &candidate = aliasCandidates_.at(i);
        const ushort first = static_cast<ushort>(candidate.alias.front().toLower().unicode());
        aliasBuckets_[first].append(&candidate);
    }
    aliasIndexRevision_ = revision;
    ++aliasIndexBuildCount_;
}

QVector<Message::Segment> EmoteCatalog::resolveAliases(
    const QVector<Message::Segment> &segments) const
{
    if (!repository_) {
        return segments;
    }

    rebuildAliasIndex();

    QVector<Message::Segment> result;
    const auto appendText = [&result](const QString &text) {
        if (text.isEmpty()) {
            return;
        }
        if (!result.isEmpty() &&
            result.last().kind == Message::Segment::Kind::Text) {
            result.last().text += text;
        } else {
            Message::Segment segment;
            segment.kind = Message::Segment::Kind::Text;
            segment.text = text;
            result.append(std::move(segment));
        }
    };

    for (const Message::Segment &segment : segments) {
        // Only Text runs are re-parsed. Native emote segments (and any
        // already-resolved 7TV segment) ride through untouched (T-02-25).
        if (segment.kind != Message::Segment::Kind::Text) {
            result.append(segment);
            continue;
        }

        QString remaining = segment.text;
        while (!remaining.isEmpty()) {
            // Scan left-to-right and inspect only the current character's
            // bucket. The first literal, token-bounded EXACT-CASE prefix wins;
            // descending name length supplies the longest-at-tie rule. Matching
            // is strictly case-sensitive (damn ≠ DAMN ≠ Damn): a word renders
            // as an emote only when it equals the emote's exact name.
            int matchPosition = -1;
            const Candidate *match = nullptr;
            const QStringView remainingView(remaining);
            for (int position = 0; position < remaining.size(); ++position) {
                const ushort first =
                    static_cast<ushort>(remaining.at(position).toLower().unicode());
                const auto bucket = aliasBuckets_.constFind(first);
                if (bucket == aliasBuckets_.constEnd()) {
                    continue;
                }
                for (const Candidate *candidate : bucket.value()) {
                    const int exactSize = candidate->exactName.size();
                    if (position + exactSize > remaining.size()
                        || !remainingView.mid(position, exactSize)
                                .startsWith(QStringView(candidate->exactName))) {
                        continue;
                    }
                    if (!tokenBounded(remaining, position, candidate->exactName)) {
                        continue;
                    }
                    matchPosition = position;
                    match = candidate;
                    break;
                }
                if (match != nullptr) {
                    break;
                }
            }
            if (match == nullptr) {
                appendText(remaining);
                break;
            }

            const int matchLength = match->exactName.size();
            appendText(remaining.left(matchPosition));
            Message::Segment emote;
            emote.kind = Message::Segment::Kind::Emote;
            // Alt text is exactly what the user typed, preserving its case.
            emote.text = remaining.mid(matchPosition, matchLength);
            emote.emoteId = match->emote.id;
            emote.source = Message::Segment::Source::SevenTV;
            emote.animated = match->emote.animated;
            result.append(std::move(emote));
            remaining.remove(0, matchPosition + matchLength);
        }
    }
    return result;
}

QString EmoteCatalog::rewriteNativeTokens(const QString &text) const
{
    if (!repository_ || text.isEmpty()) {
        return text;
    }
    const QHash<QString, QString> natives = repository_->observedNativeNames();
    if (natives.isEmpty()) {
        return text;
    }

    struct NativeCandidate
    {
        QString name;
        QString id;
    };
    QVector<NativeCandidate> candidates;
    candidates.reserve(natives.size());
    for (auto it = natives.cbegin(); it != natives.cend(); ++it) {
        if (EmoteRepository::isValidNativeId(it.key()) && !it.value().isEmpty()) {
            candidates.append(NativeCandidate{it.value(), it.key()});
        }
    }
    if (candidates.isEmpty()) {
        return text;
    }
    // Longest name first so "peepoHappy" beats "peepo"; the id tiebreak keeps
    // two same-named natives deterministic across QHash orders.
    std::stable_sort(candidates.begin(), candidates.end(),
                     [](const NativeCandidate &a, const NativeCandidate &b) {
                         if (a.name.size() != b.name.size()) {
                             return a.name.size() > b.name.size();
                         }
                         const int lexical = a.name.compare(b.name, Qt::CaseInsensitive);
                         if (lexical != 0) {
                             return lexical < 0;
                         }
                         return a.id < b.id;
                     });
    QHash<ushort, QVector<const NativeCandidate *>> buckets;
    for (const NativeCandidate &candidate : candidates) {
        buckets[static_cast<ushort>(candidate.name.front().toLower().unicode())]
            .append(&candidate);
    }

    const auto rewriteRun = [&buckets](const QString &run) {
        QString out;
        out.reserve(run.size());
        const QStringView view(run);
        int cursor = 0;
        while (cursor < run.size()) {
            const auto bucket = buckets.constFind(
                static_cast<ushort>(run.at(cursor).toLower().unicode()));
            const NativeCandidate *match = nullptr;
            if (bucket != buckets.constEnd()) {
                for (const NativeCandidate *candidate : bucket.value()) {
                    if (candidate->name.size() > run.size() - cursor) {
                        continue;
                    }
                    // Strict case-sensitive: only the exact name is rewritten;
                    // a different casing (e.g. "PEEPO") stays literal text.
                    if (!view.mid(cursor, candidate->name.size())
                             .startsWith(QStringView(candidate->name))) {
                        continue;
                    }
                    if (!tokenBounded(run, cursor, candidate->name)) {
                        continue;
                    }
                    match = candidate;
                    break;
                }
            }
            if (match == nullptr) {
                out += run.at(cursor);
                ++cursor;
                continue;
            }
            out += QLatin1String("[emote:");
            out += match->id;
            out += QLatin1Char(':');
            out += match->name;
            out += QLatin1Char(']');
            cursor += match->name.size();
        }
        return out;
    };

    // An existing token is never rewritten again: a pasted
    // [emote:1:name] would otherwise become [emote:1:[emote:1:name]].
    static const QRegularExpression tokenPattern(
        QStringLiteral("\\[emote:(\\d+):([^\\]]+)\\]"));
    QString out;
    out.reserve(text.size());
    int cursor = 0;
    auto matches = tokenPattern.globalMatch(text);
    while (matches.hasNext()) {
        const QRegularExpressionMatch match = matches.next();
        out += rewriteRun(text.mid(cursor, match.capturedStart() - cursor));
        out += match.captured(0);
        cursor = match.capturedEnd();
    }
    out += rewriteRun(text.mid(cursor));
    return out;
}

} // namespace whisper
