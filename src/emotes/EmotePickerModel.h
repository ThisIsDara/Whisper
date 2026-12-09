#pragma once

// 03-04 Task 1 (EMOT-02): the picker's row model. It reads the typed 7TV index
// owned by EmoteRepository — channel aliases, then global aliases, then native
// names observed from [emote:id:name] tokens — deduplicates by lowercased name
// with channel > global > native priority, and serves a literal startsWith
// filter. No endpoint string, no QNAM, no regex and no QML lives here: the
// model is the one place where remote alias strings become display rows.
//
// Source strings are fixed ("7tv-channel", "7tv-global", "kick") so QML can
// label sections without parsing an id or a URL. Picker frames are STILLS: an
// animated emote exposes its animated file (QML draws frame 0, because 7TV's
// static_name can be a placeholder); the `animated` flag travels with the row
// so the message delegate — not the grid — decides whether to animate.

#include "chat/Message.h"

#include <QAbstractListModel>
#include <QHash>
#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

namespace whisper {

class ChatMessageModel;
class EmoteCatalog;
class EmoteRepository;

class EmotePickerModel : public QAbstractListModel
{
    Q_OBJECT
    Q_PROPERTY(QVariantList recents READ recents NOTIFY recentsChanged)
    // 03-04 Task 3: the composer reads the current literal-prefix match set
    // without reaching into GridView internals. Emitted on every re-filter.
    Q_PROPERTY(int count READ count NOTIFY countChanged)
    // 2026-12-07 (picker redesign): the source tab strip narrows the same
    // filtered row set — one seam for prefix and tab, so a cell can never
    // disagree with the tab that was clicked. Empty means every source.
    Q_PROPERTY(QString sourceFilter READ sourceFilter WRITE setSourceFilter
                   NOTIFY sourceFilterChanged)

public:
    enum Roles {
        NameRole = Qt::UserRole + 1,
        ImageUrlRole,
        SourceRole,
        IsAnimatedRole,
        // Additive: the QML cell needs the id to emit emoteChosen(name,
        // source, id) and to key a recents triple. It is not a new catalog
        // concept — every row already carries one internally.
        IdRole,
    };
    Q_ENUM(Roles)

    // Beside the role enum, exactly as kUnreadCap sits beside TabListModel's
    // registry roles. Recents are newest-first and capped at 24.
    static constexpr int kRecentsCap = 24;

    // A recents entry is identified by the (source, id, name) triple. The two
    // derived fields are display data resolved at record time, never part of
    // the identity comparison.
    struct Recent
    {
        QString source;
        QString id;
        QString name;
        QString imageUrl;
        bool animated = false;

        bool sameTriple(const Recent &other) const
        {
            return source == other.source && id == other.id &&
                   name.compare(other.name, Qt::CaseInsensitive) == 0;
        }
    };

    explicit EmotePickerModel(QObject *parent = nullptr);
    ~EmotePickerModel() override;

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    // Non-owning pointer into Application's EmoteRepository. A nullptr clears
    // the seed; a set triggers a full rebuild. The model never outlives the
    // repository (Application tears the engine down first).
    void setRepository(const EmoteRepository *repository);

    // Rebuild the seeded rows from the repository, then re-apply the filter.
    Q_INVOKABLE void refresh();

    // A literal, case-insensitive prefix predicate over each row's name. No
    // QRegularExpression and no QString::normalized: aliases carry regex
    // metacharacters and zero-width characters that must match byte-for-byte.
    Q_INVOKABLE void search(const QString &prefix);
    Q_INVOKABLE void clearSearch();

    QString sourceFilter() const { return sourceFilter_; }
    void setSourceFilter(const QString &source);

    // Persist a newest-first, 24-capped recents list under "emotes/recents".
    Q_INVOKABLE void recordRecent(const QString &source, const QString &id,
                                  const QString &name);
    // Convenience for QML cells: record the current filtered row at `row`.
    Q_INVOKABLE void recordRecentRow(int row);

    QVariantList recents() const;
    QVariantMap recentAt(int row) const;
    int recentsCount() const { return recents_.size(); }

    int count() const { return filtered_.size(); }
    // Typed view of one filtered row — the composer's suggestion surface
    // needs name/source/id without depending on QML delegate internals.
    Q_INVOKABLE QVariantMap rowAt(int row) const;

    // The text the composer must insert for a row named `name` (its display
    // name or its alias). Returns the 7TV alias — the only text that resolves —
    // or the input unchanged when nothing matches.
    Q_INVOKABLE QString insertTextFor(const QString &name) const;

    // Pure helper — the cap/move/drop contract is exercised directly by the
    // offline fixtures with no QSettings and no model instance required.
    static QVector<Recent> mergeRecents(const QVector<Recent> &existing,
                                        const Recent &entry,
                                        int cap = kRecentsCap);

signals:
    void recentsChanged();
    void countChanged();
    void sourceFilterChanged();

private:
    struct Row
    {
        QString name;
        // Original-cased active alias for 7TV rows (falls back to `name`);
        // identical to `name` for native Kick rows. Inserted by the composer.
        QString insertName;
        QString imageUrl;
        QString source;
        QString id;
        bool animated = false;
    };

    void assertGuiThread() const;
    void applyFilter();
    void loadRecents();
    void saveRecents() const;
    Row rowFor(const Recent &recent) const;

    const EmoteRepository *repository_ = nullptr;
    QVector<Row> seeded_;
    QVector<Row> filtered_;
    QVector<Recent> recents_;
    QString filter_;
    QString sourceFilter_;
};

// Composition-root wiring shared by Application::init() and the offline
// fixture: install both chat seams on ONE tab model. The alias resolver is
// read by QML; the native-name observer runs at the enqueue boundary (live
// and history alike), never from a data()/role read. One call per tab row —
// including rows opened after launch — so the picker sees every native emote
// that actually appears in chat (LOCKED DECISION 3).
void bindChatEmoteHooks(ChatMessageModel *model, EmoteCatalog *catalog,
                        EmoteRepository *repository, EmotePickerModel *picker);

} // namespace whisper
