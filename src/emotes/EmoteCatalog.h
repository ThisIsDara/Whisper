#pragma once

// The ONE seam for 7TV/Kick emote catalog knowledge. 7TV v3 is in maintenance
// mode (03-RESEARCH §"7TV on Kick"): every endpoint string, every JSON shape
// and every CDN host convention stays in this file's .cpp, and every remote
// answer is normalized here before anything else can consume it.
//
// The pure parse helpers are the fixture-proof surface: bytes in, typed
// results out, no I/O and no state (the same discipline as KickRest.h:87-95).

#include "chat/Message.h"

#include <QByteArray>
#include <QHash>
#include <QJsonValue>
#include <QNetworkAccessManager>
#include <QObject>
#include <QSet>
#include <QString>
#include <QUrl>
#include <QVector>

#include <expected>
#include <functional>
#include <limits>
#include <optional>

class QNetworkReply;

namespace whisper {

class EmoteRepository;

// Typed failure vocabulary for every catalog path (T-3-12): a maintenance-mode
// drift, a failed user_id lookup or a malformed body is an honest error value,
// never an exception, a crash, or a fabricated emote.
enum class CatalogErrorKind {
    Parse,     // malformed JSON / missing required fields
    NotFound,  // lookup returned no usable id or alias
    Rejected,  // host/scheme/id failed validation
    Network,   // transport failure or timeout
    Http,      // non-2xx response
};

struct CatalogError {
    CatalogErrorKind kind = CatalogErrorKind::Parse;
    int httpStatus = 0;
    QString detail;
};

// One indexed 7TV emote. `alias` is ActiveEmoteModel.name — what the user
// actually types — while `displayName` keeps data.name for debug/display only
// (Pitfall 4: BASED vs TOOBASED). `host` is normalized to an allowlisted https
// URL; `animatedFile` is files[].name and `staticFile` is files[].static_name.
struct CatalogEmote {
    QString id;           // 7TV ULID
    QString alias;        // lowercased alias used for matching
    // The alias exactly as ActiveEmoteModel.name carried it. This — not
    // data.name — is what the composer must insert: 63 of this channel's 985
    // emotes have a display name that resolves to nothing.
    QString insertName;
    QString displayName;  // canonical data.name — never matched against
    QString host;         // normalized https://cdn.7tv.app/emote/<id>
    QString animatedFile; // file.name (e.g. "1x.webp")
    QString staticFile;   // file.static_name (e.g. "1x_static.webp")
    bool animated = false;
    QString setId;
};

using CatalogSet = QVector<CatalogEmote>;
using ChannelIdResult = std::expected<QString, CatalogError>; // numeric id, as text
using CatalogSetResult = std::expected<CatalogSet, CatalogError>;

// 03.4: one Kick native emote (id is the numeric files.kick.com id, name is
// what the user types). No files, no host, no 7TV concepts — the picker builds
// the native URL from the validated id alone.
struct NativeEmote {
    QString id;
    QString name;
};

using NativeSet = QVector<NativeEmote>;
using NativeSetResult = std::expected<NativeSet, CatalogError>;

class EmoteCatalog : public QObject
{
    Q_OBJECT

public:
    using ChannelIdCallback = std::function<void(ChannelIdResult)>;
    using SetCallback = std::function<void(CatalogSetResult)>;
    using NativeSetCallback = std::function<void(NativeSetResult)>;

    explicit EmoteCatalog(EmoteRepository *repository, QObject *parent = nullptr);
    ~EmoteCatalog() override;

    // The production catalog User-Agent, derived from the one CMake project
    // version. `--print-profile` reads this same accessor so identity drift
    // between the executable and real catalog requests is observable.
    [[nodiscard]] static QByteArray userAgent();

    EmoteCatalog(const EmoteCatalog &) = delete;
    EmoteCatalog &operator=(const EmoteCatalog &) = delete;

    // Three typed wrappers. The three endpoint strings live ONLY in the .cpp.
    // GET https://kick.com/api/v1/channels/<slug> → numeric user_id (the 7TV
    // KICK platform id — NOT the channel or chatroom id).
    void resolveUserId(const QString &slug, ChannelIdCallback done);
    // GET https://7tv.io/v3/users/KICK/<user_id> → the channel's active set.
    void fetchChannelSet(const QString &userId, SetCallback done);
    // GET https://7tv.io/v3/emote-sets/global → the global set (fetched once).
    void fetchGlobalSet(SetCallback done);

    // 03.4: GET https://kick.com/emotes/<slug> → every Kick emote the channel
    // can use (its own set plus Kick's Global/Emojis groups). These are the
    // NATIVE emotes; they are not in any 7TV set, so without this fetch the
    // picker could only ever list the natives that already appeared in chat.
    // Anonymous, same host family as resolveUserId, no credentials.
    void fetchKickNativeSet(const QString &slug, NativeSetCallback done);

    // Idempotent teardown: aborts in-flight replies without firing callbacks.
    void close();

    // 05-16 (POLH-02): drop every pooled keep-alive socket so the next
    // request follows the currently applied application proxy. Null-safe
    // before the first request and after close(), idempotent, and clears
    // ONLY the transport connection pool — no cookies, no cache contents
    // (the repository and any downloaded bytes are untouched). Lifecycle
    // hook only: no proxy policy lives here.
    void clearConnectionCache()
    {
        if (network_ != nullptr) {
            network_->clearConnectionCache();
        }
    }

    // ── Pure parse helpers — the ONLY surface the offline fixtures exercise ──

    // Remote user IDs must be finite, integral, positive and exactly
    // representable (<= 2^53) before any qint64 conversion. Digit-only strings
    // use checked integer parsing directly; they never pass through double.
    [[nodiscard]] static std::optional<qint64> parseExactUserId(const QJsonValue &value);

    // {"user_id":68534} and {"user_id":"68534"} both yield "68534".
    [[nodiscard]] static ChannelIdResult parseChannelBody(const QByteArray &body);

    // EmoteSetModel.emotes[] → indexed rows. Alias comes from
    // ActiveEmoteModel.name; entries with a bad host or id are DROPPED.
    [[nodiscard]] static CatalogSetResult parseEmoteSet(const QByteArray &body,
                                                        const QString &setId = {});

    // 03.4: Kick's channel-emote body — an ARRAY of groups, each
    // {"name":..., "emotes":[{"id":<number|string>,"name":...,"subscribers_only":bool}]}.
    // The channel's own group usually has an empty name; Kick's older clients
    // show Global/Emojis the same way. Rows with a non-numeric id, an empty or
    // hostile name, or a duplicate id are DROPPED. A body that is not an array
    // is a Parse error; an array with no usable rows is a valid empty set.
    [[nodiscard]] static NativeSetResult parseKickEmoteGroups(const QByteArray &body);

    // "//cdn.7tv.app/emote/<id>" → "https://cdn.7tv.app/emote/<id>". Only
    // allowlisted hosts with an https scheme survive (T-3-08).
    [[nodiscard]] static std::expected<QString, CatalogError> normalizeHostUrl(
        const QString &rawHostUrl);

    // Normalized host + one file name → one canonical https image URL.
    [[nodiscard]] static std::expected<QString, CatalogError> imageUrlFor(
        const CatalogEmote &emote, bool animated);

    // 03-03 Task 2: alias matching over Text segments only. Lives here so all
    // catalog knowledge is behind one seam; ChatMessageModel calls it through
    // a small chat-owned resolver interface.
    [[nodiscard]] QVector<Message::Segment> resolveAliases(
        const QVector<Message::Segment> &segments) const;

    // 2026-12-02 emote fix: Kick renders an emote only from its wire token
    // [emote:<id>:<name>] — a plain typed name stays literal text for every
    // other Kick client (confirmed against 34k recorded frames: native emotes
    // occur 0 times as plain content and dozens of times as tokens). Rewrite
    // every token-bounded observed native name into that token. 7TV names are
    // left alone: they resolve client-side from plain text. Matches inside an
    // existing token are never touched, and the longest name wins.
    [[nodiscard]] QString rewriteNativeTokens(const QString &text) const;

    // Deterministic diagnostics for the production role-read path. A warm
    // index has one build and one full-catalog read for its current revision;
    // unchanged-revision resolver calls leave both counters untouched.
    [[nodiscard]] quint64 aliasIndexRevision() const { return aliasIndexRevision_; }
    [[nodiscard]] quint64 aliasIndexBuildCount() const { return aliasIndexBuildCount_; }
    [[nodiscard]] quint64 aliasCatalogReadCount() const { return aliasCatalogReadCount_; }

    EmoteRepository *repository() const { return repository_; }

private:
    struct Candidate {
        QString alias;     // lowercased key for bucketing/length ordering
        QString exactName; // the emote's insertName (or alias when empty)
        CatalogEmote emote;
    };

    void rebuildAliasIndex() const;
    QNetworkReply *makeRequest(const QUrl &url, std::function<void(QNetworkReply *)> done);
    void retireReply(QNetworkReply *reply);

    EmoteRepository *repository_ = nullptr;
    QNetworkAccessManager *network_ = nullptr;
    QSet<QNetworkReply *> activeReplies_;

    // 05-43: one stable longest-first index per active-7TV catalog revision.
    // Buckets contain pointers into the final, immutable-until-next-rebuild
    // candidate vector; unchanged role reads never copy, sort, or scan the
    // complete catalog.
    mutable quint64 aliasIndexRevision_ = std::numeric_limits<quint64>::max();
    mutable quint64 aliasIndexBuildCount_ = 0;
    mutable quint64 aliasCatalogReadCount_ = 0;
    mutable QVector<Candidate> aliasCandidates_;
    mutable QHash<ushort, QVector<const Candidate *>> aliasBuckets_;
};

} // namespace whisper
