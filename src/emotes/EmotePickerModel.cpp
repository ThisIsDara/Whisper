#include "emotes/EmotePickerModel.h"

#include "chat/ChatMessageModel.h"
#include "emotes/EmoteCatalog.h"
#include "emotes/EmoteRepository.h"
#include "emotes/KickEmoteDefaults.h"

#include <QCoreApplication>
#include <QLatin1String>
#include <QSettings>
#include <QThread>
#include <QUrl>
#include <QVariant>
#include <QVariantList>
#include <QVariantMap>

#include <algorithm>

namespace whisper {

namespace {

// Namespaced exactly like ThemeController's settings: one key, one list,
// newest first, capped at kRecentsCap. No other setting is touched.
constexpr QLatin1String kRecentsKey("emotes/recents");

QString gridImageUrlFor(const CatalogEmote &emote)
{
    // 03.4: an ANIMATED emote asks for its animated file, not static_name.
    // 7TV advertises static_name even when the CDN only serves a 34-byte
    // placeholder (FeelsLagMan: 1x_static.webp is 34 bytes against 5,448 for
    // 1x.webp), which decoded to a meaningless dot — the cell looked
    // half-loaded. QML's Image draws frame 0 of a WebP, so the animated file
    // is a correct still.
    if (emote.animated) {
        if (const auto url = EmoteCatalog::imageUrlFor(emote, true); url.has_value()) {
            return *url;
        }
    }
    // A static emote (or a rejected animated URL) falls back to the still, and
    // finally to the animated file. A rejected URL yields an empty string,
    // which is the QML signal for a text-only cell.
    if (const auto url = EmoteCatalog::imageUrlFor(emote, false); url.has_value()) {
        return *url;
    }
    if (const auto url = EmoteCatalog::imageUrlFor(emote, true); url.has_value()) {
        return *url;
    }
    return QString();
}

QString nativeImageUrl(const QString &id)
{
    // 2026-12-07: Kick's Global/Emojis emotes ship as downscaled stills, so a
    // bundled default never leaves the app for an image. Anything else (a
    // channel-specific native) keeps the immutable CDN URL.
    if (const QString bundled = KickEmoteDefaults::bundledImageUrl(id);
        !bundled.isEmpty()) {
        return bundled;
    }
    // Native ids are digits-only (validated in EmoteRepository before the
    // name is observed), so this cannot inject a path or a second URL.
    return QStringLiteral("https://files.kick.com/emotes/") + id +
           QStringLiteral("/fullsize");
}

int sourcePriority(const QString &source)
{
    if (source == QLatin1String("7tv-channel")) {
        return 0;
    }
    if (source == QLatin1String("7tv-global")) {
        return 1;
    }
    return 2; // kick
}

} // namespace

EmotePickerModel::EmotePickerModel(QObject *parent)
    : QAbstractListModel(parent)
{
    loadRecents();
}

EmotePickerModel::~EmotePickerModel() = default;

int EmotePickerModel::rowCount(const QModelIndex &parent) const
{
    if (parent.isValid()) {
        return 0;
    }
    return filtered_.size();
}

QVariant EmotePickerModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= filtered_.size() ||
        index.column() != 0) {
        return {};
    }
    const Row &row = filtered_.at(index.row());
    switch (role) {
    case NameRole:
        return row.name;
    case ImageUrlRole:
        return row.imageUrl;
    case SourceRole:
        return row.source;
    case IsAnimatedRole:
        return row.animated;
    case IdRole:
        return row.id;
    default:
        return {};
    }
}

QHash<int, QByteArray> EmotePickerModel::roleNames() const
{
    return {{NameRole, "name"},
            {ImageUrlRole, "imageUrl"},
            {SourceRole, "source"},
            {IsAnimatedRole, "isAnimated"},
            {IdRole, "id"}};
}

void EmotePickerModel::setRepository(const EmoteRepository *repository)
{
    assertGuiThread();
    repository_ = repository;
    refresh();
}

void EmotePickerModel::refresh()
{
    assertGuiThread();
    seeded_.clear();

    if (repository_) {
        struct Candidate
        {
            Row row;
            int priority = 0;
        };
        QVector<Candidate> candidates;

        const auto addSet = [&candidates](const CatalogSet &set, const QString &source) {
            for (const CatalogEmote &emote : set) {
                if (emote.alias.isEmpty()) {
                    continue;
                }
                Row row;
                row.name = emote.displayName.isEmpty() ? emote.alias : emote.displayName;
                row.insertName = emote.insertName.isEmpty() ? row.name : emote.insertName;
                row.imageUrl = gridImageUrlFor(emote);
                row.source = source;
                row.id = emote.id;
                row.animated = emote.animated;
                candidates.append(Candidate{row, sourcePriority(source)});
            }
        };
        // Fixed order: channel first, then global, then observed native.
        addSet(repository_->channelEmotes(), QStringLiteral("7tv-channel"));
        addSet(repository_->globalEmotes(), QStringLiteral("7tv-global"));

        const QHash<QString, QString> natives = repository_->observedNativeNames();
        for (auto it = natives.cbegin(); it != natives.cend(); ++it) {
            if (!EmoteRepository::isValidNativeId(it.key()) || it.value().isEmpty()) {
                continue;
            }
            Row row;
            row.name = it.value();
            row.insertName = it.value();
            row.imageUrl = nativeImageUrl(it.key());
            row.source = QStringLiteral("kick");
            row.id = it.key();
            row.animated = false;
            candidates.append(Candidate{row, 2});
        }

        // Stable order for equal keys: priority first, then lowercased name,
        // then the exact name so two case variants (damn/DAMN) have a fixed
        // order independent of QHash iteration.
        std::stable_sort(candidates.begin(), candidates.end(),
                         [](const Candidate &a, const Candidate &b) {
                             if (a.priority != b.priority) {
                                 return a.priority < b.priority;
                             }
                             const QString aLower = a.row.name.toLower();
                             const QString bLower = b.row.name.toLower();
                             if (aLower != bLower) {
                                 return aLower < bLower;
                             }
                             return a.row.name < b.row.name;
                         });

        QSet<QString> seen;
        for (const Candidate &candidate : candidates) {
            // 2026-12-09: dedupe on the EXACT name. Two emotes whose names
            // differ only by case (damn/DAMN) are distinct, selectable rows so
            // each spelling can be inserted; only an identical spelling
            // collapses (channel > global > native: first candidate wins).
            const QString key = candidate.row.name;
            if (seen.contains(key)) {
                continue;
            }
            seen.insert(key);
            seeded_.append(candidate.row);
        }
    }

    applyFilter();
}

void EmotePickerModel::search(const QString &prefix)
{
    assertGuiThread();
    filter_ = prefix;
    applyFilter();
}

void EmotePickerModel::clearSearch()
{
    assertGuiThread();
    filter_.clear();
    applyFilter();
}

void EmotePickerModel::setSourceFilter(const QString &source)
{
    assertGuiThread();
    if (sourceFilter_ == source) {
        return;
    }
    sourceFilter_ = source;
    applyFilter();
    Q_EMIT sourceFilterChanged();
}

void EmotePickerModel::applyFilter()
{
    beginResetModel();
    filtered_.clear();
    for (const Row &row : seeded_) {
        // Both predicates are literal and independent: the tab chooses the
        // source, the composer/search field chooses the name prefix. An empty
        // value on either side means "everything".
        if (!sourceFilter_.isEmpty() && row.source != sourceFilter_) {
            continue;
        }
        if (!filter_.isEmpty()
            && !row.name.startsWith(filter_, Qt::CaseInsensitive)) {
            continue;
        }
        filtered_.append(row);
    }
    endResetModel();
    Q_EMIT countChanged();
}

QVariantMap EmotePickerModel::rowAt(int row) const
{
    if (row < 0 || row >= filtered_.size()) {
        return {};
    }
    const Row &entry = filtered_.at(row);
    QVariantMap map;
    map.insert(QStringLiteral("name"), entry.name);
    map.insert(QStringLiteral("imageUrl"), entry.imageUrl);
    map.insert(QStringLiteral("source"), entry.source);
    map.insert(QStringLiteral("id"), entry.id);
    map.insert(QStringLiteral("isAnimated"), entry.animated);
    return map;
}

QString EmotePickerModel::insertTextFor(const QString &name) const
{
    const QString needle = name.trimmed();
    if (needle.isEmpty()) {
        return name;
    }
    const auto textFor = [](const Row &row) {
        return row.insertName.isEmpty() ? row.name : row.insertName;
    };
    // 2026-12-09: exact match first so two case variants (damn/DAMN) each
    // insert their own spelling. This is insertion of a row the user
    // explicitly chose, not text rendering, so a case-insensitive fallback
    // still hands back some row's exact spelling (e.g. "ppbed" → "ppBed").
    for (const Row &row : seeded_) {
        if (row.insertName == needle || row.name == needle) {
            return textFor(row);
        }
    }
    for (const Row &row : seeded_) {
        if (row.name.compare(needle, Qt::CaseInsensitive) == 0
            || row.insertName.compare(needle, Qt::CaseInsensitive) == 0) {
            return textFor(row);
        }
    }
    return name;
}

void EmotePickerModel::recordRecent(const QString &source, const QString &id,
                                    const QString &name)
{
    assertGuiThread();
    if (source.isEmpty() || id.isEmpty() || name.isEmpty()) {
        return;
    }
    Recent entry{source, id, name};
    const Row resolved = rowFor(entry);
    entry.imageUrl = resolved.imageUrl;
    entry.animated = resolved.animated;

    const QVector<Recent> merged = mergeRecents(recents_, entry);
    if (merged.size() == recents_.size() && !merged.isEmpty() &&
        merged.first().sameTriple(entry) && !recents_.isEmpty() &&
        recents_.first().sameTriple(entry)) {
        return; // already newest — no settings write, no signal
    }
    recents_ = merged;
    saveRecents();
    Q_EMIT recentsChanged();
}

void EmotePickerModel::recordRecentRow(int row)
{
    assertGuiThread();
    if (row < 0 || row >= filtered_.size()) {
        return;
    }
    const Row &chosen = filtered_.at(row);
    recordRecent(chosen.source, chosen.id, chosen.name);
}

QVariantList EmotePickerModel::recents() const
{
    QVariantList result;
    result.reserve(recents_.size());
    for (const Recent &entry : recents_) {
        QVariantMap map;
        map.insert(QStringLiteral("name"), entry.name);
        map.insert(QStringLiteral("imageUrl"), entry.imageUrl);
        map.insert(QStringLiteral("source"), entry.source);
        map.insert(QStringLiteral("id"), entry.id);
        map.insert(QStringLiteral("isAnimated"), entry.animated);
        result.append(map);
    }
    return result;
}

QVariantMap EmotePickerModel::recentAt(int row) const
{
    if (row < 0 || row >= recents_.size()) {
        return {};
    }
    const Recent &entry = recents_.at(row);
    QVariantMap map;
    map.insert(QStringLiteral("name"), entry.name);
    map.insert(QStringLiteral("imageUrl"), entry.imageUrl);
    map.insert(QStringLiteral("source"), entry.source);
    map.insert(QStringLiteral("id"), entry.id);
    map.insert(QStringLiteral("isAnimated"), entry.animated);
    return map;
}

QVector<EmotePickerModel::Recent> EmotePickerModel::mergeRecents(
    const QVector<Recent> &existing, const Recent &entry, int cap)
{
    QVector<Recent> result;
    if (cap <= 0 || entry.source.isEmpty() || entry.id.isEmpty() || entry.name.isEmpty()) {
        return result;
    }
    result.append(entry);
    for (const Recent &candidate : existing) {
        if (candidate.sameTriple(entry)) {
            continue; // move-to-front, never duplicate
        }
        result.append(candidate);
    }
    if (result.size() > cap) {
        result.resize(cap); // drop the oldest tail
    }
    return result;
}

namespace {

// A persisted recents blob is settings data, not a trusted catalog: only the
// two immutable hosts the picker actually produces (plus a bundled qrc asset)
// may reach QML's Image as a URL.
bool isSafeRecentImageUrl(const QString &url)
{
    if (url.isEmpty()) {
        return true;
    }
    if (url.startsWith(QLatin1String("qrc:/"))) {
        return true;
    }
    const QUrl parsed(url);
    if (parsed.scheme() != QLatin1String("https")) {
        return false;
    }
    const QString host = parsed.host();
    return host == QLatin1String("cdn.7tv.app")
        || host == QLatin1String("files.kick.com");
}

} // namespace

void EmotePickerModel::loadRecents()
{
    QSettings settings;
    const QVariantList stored = settings.value(kRecentsKey).toList();
    recents_.clear();
    recents_.reserve(qMin(stored.size(), kRecentsCap));
    for (const QVariant &value : stored) {
        if (recents_.size() >= kRecentsCap) {
            break; // a corrupted/oversized blob can never grow the list
        }
        const QVariantMap map = value.toMap();
        Recent entry;
        entry.source = map.value(QStringLiteral("source")).toString();
        entry.id = map.value(QStringLiteral("id")).toString();
        entry.name = map.value(QStringLiteral("name")).toString();
        entry.imageUrl = map.value(QStringLiteral("imageUrl")).toString();
        entry.animated = map.value(QStringLiteral("isAnimated")).toBool();
        if (entry.source.isEmpty() || entry.id.isEmpty() || entry.name.isEmpty()) {
            continue;
        }
        // Re-validate both the source tag and the id shape: a stale or edited
        // blob must not resurrect a row the live model could never produce.
        if (entry.source == QLatin1String("kick")) {
            if (!EmoteRepository::isValidNativeId(entry.id)) {
                continue;
            }
        } else if (entry.source == QLatin1String("7tv-global")
                   || entry.source == QLatin1String("7tv-channel")) {
            if (!EmoteRepository::isValidSevenTvId(entry.id)) {
                continue;
            }
        } else {
            continue;
        }
        if (!isSafeRecentImageUrl(entry.imageUrl)) {
            entry.imageUrl.clear(); // keep the emote, drop the hostile URL
        }
        recents_.append(entry);
    }
}

void EmotePickerModel::saveRecents() const
{
    QSettings settings;
    settings.setValue(kRecentsKey, recents());
    settings.sync();
}

EmotePickerModel::Row EmotePickerModel::rowFor(const Recent &recent) const
{
    Row row;
    if (!repository_) {
        return row;
    }
    if (recent.source == QLatin1String("kick")) {
        if (EmoteRepository::isValidNativeId(recent.id)) {
            row.imageUrl = nativeImageUrl(recent.id);
        }
        return row;
    }
    const CatalogSet candidates = recent.source == QLatin1String("7tv-channel")
                                      ? repository_->channelEmotes()
                                      : repository_->globalEmotes();
    for (const CatalogEmote &emote : candidates) {
        if (emote.id == recent.id) {
            row.imageUrl = gridImageUrlFor(emote);
            row.animated = emote.animated;
            break;
        }
    }
    return row;
}

void EmotePickerModel::assertGuiThread() const
{
    // Single-threaded QML is the hot-reload-safe architecture (Pitfall 6).
    Q_ASSERT(QThread::currentThread() == QCoreApplication::instance()->thread());
}

void bindChatEmoteHooks(ChatMessageModel *model, EmoteCatalog *catalog,
                        EmoteRepository *repository, EmotePickerModel *picker)
{
    if (!model) {
        return;
    }
    if (catalog) {
        model->setAliasResolver([catalog](const QVector<Message::Segment> &segments) {
            return catalog->resolveAliases(segments);
        });
        // The same catalog owns the outgoing wire vocabulary: native emotes
        // must travel as Kick's [emote:id:name] token, 7TV names as plain text.
        model->setSendRewriter([catalog](const QString &text) {
            return catalog->rewriteNativeTokens(text);
        });
    }

    // Native names are learned from the emote runs the Kick parser already
    // produced; no second parser and no QML string interpretation. A refresh
    // happens only when a new (valid) id/name pair is actually observed.
    model->setMessageObserver(
        [repository, picker](const QVector<Message::Segment> &segments) {
            if (!repository || !picker) {
                return;
            }
            bool changed = false;
            for (const Message::Segment &segment : segments) {
                if (segment.kind != Message::Segment::Kind::Emote
                    || segment.source != Message::Segment::Source::KickNative
                    || !EmoteRepository::isValidNativeId(segment.emoteId)
                    || segment.text.isEmpty()
                    || repository->nativeDisplayName(segment.emoteId) == segment.text) {
                    continue;
                }
                repository->observeNativeName(segment.emoteId, segment.text);
                changed = true;
            }
            if (changed) {
                picker->refresh();
            }
        });
}

} // namespace whisper
