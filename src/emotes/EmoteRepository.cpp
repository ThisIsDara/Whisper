#include "emotes/EmoteRepository.h"

namespace whisper {

namespace {

// Crockford base32 (used by 7TV ULIDs) deliberately excludes I, L, O and U.
constexpr bool isCrockfordChar(ushort c)
{
    return (c >= '0' && c <= '9') ||
           ((c >= 'A' && c <= 'Z') && c != 'I' && c != 'L' && c != 'O' && c != 'U');
}

// 2026-12-09: index by the emote's own casing so two case variants of one
// name (damn/DAMN) survive in the same set. `alias` is the lowercased key and
// is the fallback for fixture-built emotes that carry no insertName.
QString indexKeyFor(const CatalogEmote &emote)
{
    return emote.insertName.isEmpty() ? emote.alias : emote.insertName;
}

} // namespace

void EmoteRepository::setGlobalSet(const QString &setId, const CatalogSet &emotes)
{
    globalSetId_ = setId;
    globalByName_.clear();
    for (const CatalogEmote &emote : emotes) {
        const QString key = indexKeyFor(emote);
        if (!key.isEmpty()) {
            globalByName_.insert(key, emote);
        }
    }
    rebuildIdIndex();
    ++catalogRevision_;
}

void EmoteRepository::setChannelSet(const QString &setId, const CatalogSet &emotes)
{
    channelSetId_ = setId;
    channelByName_.clear();
    for (const CatalogEmote &emote : emotes) {
        const QString key = indexKeyFor(emote);
        if (!key.isEmpty()) {
            channelByName_.insert(key, emote);
        }
    }
    rebuildIdIndex();
    ++catalogRevision_;
}

void EmoteRepository::clearChannelSet()
{
    channelSetId_.clear();
    channelByName_.clear();
    rebuildIdIndex();
    ++catalogRevision_;
}

void EmoteRepository::clear()
{
    globalSetId_.clear();
    channelSetId_.clear();
    globalByName_.clear();
    channelByName_.clear();
    byId_.clear();
    nativeNames_.clear();
    defaultNativeNames_.clear();
    ++catalogRevision_;
}

const CatalogEmote *EmoteRepository::findByAlias(const QString &alias) const
{
    // Strict exact-key lookup only (case-sensitive): a word only matches an
    // emote when it equals that emote's exact name. Channel wins for the same
    // exact name, then global. No case-insensitive fallback.
    auto channelIt = channelByName_.constFind(alias);
    if (channelIt != channelByName_.constEnd()) {
        return &channelIt.value();
    }
    auto globalIt = globalByName_.constFind(alias);
    if (globalIt != globalByName_.constEnd()) {
        return &globalIt.value();
    }
    return nullptr;
}

std::expected<CatalogEmote, CatalogError> EmoteRepository::lookupAlias(
    const QString &alias) const
{
    if (const CatalogEmote *found = findByAlias(alias)) {
        return *found;
    }
    return std::unexpected(CatalogError{
        CatalogErrorKind::NotFound, 0, QStringLiteral("Emote alias is not indexed")});
}

const CatalogEmote *EmoteRepository::findById(const QString &id) const
{
    auto it = byId_.constFind(id);
    return it == byId_.constEnd() ? nullptr : &it.value();
}

CatalogSet EmoteRepository::allEmotes() const
{
    CatalogSet result;
    QSet<QString> seen;
    // Channel before global: the picker keeps the set-specific variant.
    for (auto it = channelByName_.cbegin(); it != channelByName_.cend(); ++it) {
        if (!seen.contains(it.value().id)) {
            seen.insert(it.value().id);
            result.append(it.value());
        }
    }
    for (auto it = globalByName_.cbegin(); it != globalByName_.cend(); ++it) {
        if (!seen.contains(it.value().id)) {
            seen.insert(it.value().id);
            result.append(it.value());
        }
    }
    return result;
}

void EmoteRepository::observeNativeName(const QString &id, const QString &name)
{
    if (isValidNativeId(id) && !name.isEmpty()) {
        nativeNames_.insert(id, name);
    }
}

void EmoteRepository::setNativeNames(const QHash<QString, QString> &names)
{
    // 03.4: a fetched channel set replaces the index it was observed from. The
    // same validation as observeNativeName — no fetched string is trusted.
    QHash<QString, QString> valid;
    valid.reserve(names.size());
    for (auto it = names.cbegin(); it != names.cend(); ++it) {
        if (isValidNativeId(it.key()) && !it.value().isEmpty()) {
            valid.insert(it.key(), it.value());
        }
    }
    nativeNames_ = std::move(valid);
}

void EmoteRepository::setNativeDefaults(const QHash<QString, QString> &names)
{
    // The bundled baseline is validated exactly like a fetched set: the
    // manifest is build data, but no id or name is trusted without the same
    // numeric/empty checks the wire path uses.
    QHash<QString, QString> valid;
    valid.reserve(names.size());
    for (auto it = names.cbegin(); it != names.cend(); ++it) {
        if (isValidNativeId(it.key()) && !it.value().isEmpty()) {
            valid.insert(it.key(), it.value());
        }
    }
    defaultNativeNames_ = std::move(valid);
}

void EmoteRepository::clearNativeNames()
{
    // The channel overlay is cleared on a channel switch; the bundled defaults
    // are not channel-scoped and stay available.
    nativeNames_.clear();
}

QString EmoteRepository::nativeDisplayName(const QString &id) const
{
    const auto overlay = nativeNames_.constFind(id);
    if (overlay != nativeNames_.constEnd()) {
        return overlay.value();
    }
    return defaultNativeNames_.value(id);
}

QHash<QString, QString> EmoteRepository::observedNativeNames() const
{
    if (defaultNativeNames_.isEmpty()) {
        return nativeNames_;
    }
    // Overlay wins over the bundled baseline; the caller gets one flat map.
    QHash<QString, QString> merged = defaultNativeNames_;
    for (auto it = nativeNames_.cbegin(); it != nativeNames_.cend(); ++it) {
        merged.insert(it.key(), it.value());
    }
    return merged;
}

bool EmoteRepository::isValidNativeId(const QString &id)
{
    if (id.isEmpty()) {
        return false;
    }
    for (QChar c : id) {
        const ushort code = c.unicode();
        if (code < '0' || code > '9') {
            return false;
        }
    }
    return true;
}

bool EmoteRepository::isValidSevenTvId(const QString &id)
{
    // A ULID is exactly 26 Crockford base32 characters.
    if (id.size() != 26) {
        return false;
    }
    for (QChar c : id) {
        if (!isCrockfordChar(c.unicode())) {
            return false;
        }
    }
    return true;
}

bool EmoteRepository::isKnownSevenTvId(const QString &id) const
{
    return byId_.contains(id);
}

void EmoteRepository::rebuildIdIndex()
{
    byId_.clear();
    for (auto it = globalByName_.cbegin(); it != globalByName_.cend(); ++it) {
        byId_.insert(it.value().id, it.value());
    }
    // Channel wins when the same id appears in both sets.
    for (auto it = channelByName_.cbegin(); it != channelByName_.cend(); ++it) {
        byId_.insert(it.value().id, it.value());
    }
}

} // namespace whisper
