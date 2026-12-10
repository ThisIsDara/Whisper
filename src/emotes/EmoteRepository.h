#pragma once

// The emote name index and key-validation authority. Channel aliases take
// precedence over global aliases; global takes precedence over observed native
// names. Every id is validated here before an image:// key or QUrl is built
// (ASVS V5/V6, T-3-11). No endpoint string and no JSON lives in this file —
// EmoteCatalog owns the protocol seam, this is the typed in-memory index.

#include "emotes/EmoteCatalog.h"

#include <QHash>
#include <QString>

namespace whisper {

class EmoteRepository
{
public:
    EmoteRepository() = default;

    // Replaces the set for one side. byId_ is rebuilt from both sides so a
    // channel switch can never leave stale entries addressable.
    void setGlobalSet(const QString &setId, const CatalogSet &emotes);
    void setChannelSet(const QString &setId, const CatalogSet &emotes);
    void clearChannelSet();
    void clear();

    // Strict exact-key lookup (case-sensitive): a word matches an emote only
    // when it equals that emote's exact name (insertName, or the alias for
    // fixture-built emotes). Channel wins over global for the same exact name.
    [[nodiscard]] const CatalogEmote *findByAlias(const QString &alias) const;
    // Typed lookup used by the fixtures and the resolver: a miss is a
    // CatalogError(NotFound), never an exception or a default-constructed emote.
    [[nodiscard]] std::expected<CatalogEmote, CatalogError> lookupAlias(
        const QString &alias) const;
    [[nodiscard]] const CatalogEmote *findById(const QString &id) const;

    // Monotonic active-7TV catalog revision. Every global/channel replacement
    // and clear advances it exactly once after the indexes are rebuilt; native
    // name-only changes deliberately leave it untouched.
    [[nodiscard]] quint64 catalogRevision() const { return catalogRevision_; }

    // 7TV channel + global, deduped by id with channel first (picker seed).
    [[nodiscard]] CatalogSet allEmotes() const;
    // 03-04: source-specific views. Each set is keyed by the emote's own
    // casing (insertName, falling back to the lowercased alias), so two case
    // variants of one name stay distinct rows. Read-only copies; the hash
    // index is unchanged.
    [[nodiscard]] CatalogSet channelEmotes() const { return channelByName_.values(); }
    [[nodiscard]] CatalogSet globalEmotes() const { return globalByName_.values(); }

    // Native picker catalog is seeded from names observed in live text; the
    // id must still pass ^\d+$ before it is recorded.
    void observeNativeName(const QString &id, const QString &name);
    // 03.4: replace the whole native index with a fetched channel set (every
    // Kick emote the channel can use, not just the ones already seen in chat).
    // Invalid ids/names are dropped; an empty input leaves an empty overlay.
    void setNativeNames(const QHash<QString, QString> &names);
    // 2026-12-07: the bundled Kick Global/Emojis set is a baseline beneath the
    // per-channel overlay. It survives clearNativeNames() and channel switches;
    // a fetched name for the same id still wins. Same validation as above.
    void setNativeDefaults(const QHash<QString, QString> &names);
    void clearNativeNames();
    [[nodiscard]] QString nativeDisplayName(const QString &id) const;
    // 03-04: the picker seeds its native rows from the names observed in live
    // message tokens, plus the bundled defaults. Read-only copy — the
    // repository stays the sole owner of the index, and every id here has
    // already passed isValidNativeId().
    [[nodiscard]] QHash<QString, QString> observedNativeNames() const;

    // Validation is pure so both the repository and the image provider can
    // call it. ULID = 26 Crockford base32 chars (I, L, O, U are excluded).
    [[nodiscard]] static bool isValidNativeId(const QString &id);
    [[nodiscard]] static bool isValidSevenTvId(const QString &id);

    // True only for an id present in the current channel+global index.
    [[nodiscard]] bool isKnownSevenTvId(const QString &id) const;

    [[nodiscard]] const QString &globalSetId() const { return globalSetId_; }
    [[nodiscard]] const QString &channelSetId() const { return channelSetId_; }
    [[nodiscard]] bool hasGlobalSet() const { return !globalSetId_.isEmpty(); }
    [[nodiscard]] bool hasChannelSet() const { return !channelSetId_.isEmpty(); }

private:
    void rebuildIdIndex();

    QHash<QString, CatalogEmote> globalByName_;
    QHash<QString, CatalogEmote> channelByName_;
    QHash<QString, CatalogEmote> byId_;
    QHash<QString, QString> nativeNames_;
    QHash<QString, QString> defaultNativeNames_;
    QString globalSetId_;
    QString channelSetId_;
    quint64 catalogRevision_ = 0;
};

} // namespace whisper
