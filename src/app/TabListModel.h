#pragma once

// The multi-channel tab registry (02-01): one row per open channel, each
// row OWNING its own ChatSource created through an injected factory. The
// factory type is std::function<std::unique_ptr<ChatSource>()> so this
// model never includes kick/ — Application supplies the mock/real branch
// (the same seam swap the single-source shell owned, lifted into the
// composition root). The ChatSource seam itself gains NO tab awareness:
// the registry observes it from the outside, one instance per row.

#include "chat/ChatSource.h"

#include <QAbstractListModel>
#include <QString>
#include <QStringList>

#include <functional>
#include <memory>
#include <vector>

namespace whisper {

// One registry row = one whole tab: the source (which parents the Channel
// ring + ChatMessageModel inside itself), the normalized slug, the unread
// badge count, the cached seam State, the active flag, and the
// first-Connected bookkeeping for the D2-03 persistence write.
class TabListModel : public QAbstractListModel
{
    Q_OBJECT
    // The window title binds one value; QML never tracks selection itself.
    Q_PROPERTY(QString activeSlug READ activeSlug NOTIFY activeSlugChanged)
    // The kept-alive StackLayout's currentIndex — the Repeater keeps child
    // order equal to row order, so the active ROW index is the child index
    // to show.
    Q_PROPERTY(int activeRow READ activeRow NOTIFY activeRowChanged)
    // D-17 routing state: when true, every newly opened source starts the
    // raw-frame sink before its first frame can slip past the corpus.
    Q_PROPERTY(bool rawFrameRecordingEnabled READ rawFrameRecordingEnabled
                   NOTIFY rawFrameRecordingEnabledChanged)
    // 04-UAT: the composer binds to this; a Q_INVOKABLE could not notify,
    // so the binding froze at nullptr on the first evaluation.
    Q_PROPERTY(whisper::ChatSource *activeSource READ activeSource NOTIFY activeSourceChanged)
    // 05-08 (D5-21/D5-22, POLH-02): true only after Application finished the
    // launch restore (or the smoke launch). The shell's empty-state/add-field
    // focus logic waits for this, so a restored workspace can never be raced
    // by an empty-state claim. Default false; completeLaunchRestore() flips it
    // exactly once.
    Q_PROPERTY(bool launchRestoreComplete READ launchRestoreComplete
                   NOTIFY launchRestoreCompleteChanged)

public:
    enum Roles {
        SourceRole = Qt::UserRole + 1,
        SlugRole,
        StateRole,
        UnreadRole,
        ActiveRole,
        // 05-15 (STAT-01/STAT-02, D5-07): the per-tab channel-status
        // projection. They trail the pre-existing roles so every earlier
        // role value (and the QML suites that assert them as UserRole + N)
        // is untouched. `viewers` is the pre-formatted compact copy and
        // `exactViewers` the raw qint64 — QML never formats a number (D5-08).
        StatusKnownRole,
        LiveRole,
        ViewersRole,
        TitleRole,
        ExactViewersRole,
    };

    using SourceFactory = std::function<std::unique_ptr<ChatSource>()>;

    explicit TabListModel(SourceFactory factory, QObject *parent = nullptr);
    ~TabListModel() override;

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;
    bool moveRows(const QModelIndex &sourceParent, int sourceRow, int count,
                  const QModelIndex &destinationParent, int destinationChild) override;

    // Typed slugs cross from QML here (trust boundary): trim → lowercase →
    // the Phase 1 CONN-01 rule ^[a-z0-9_-]+$. An invalid slug creates no
    // row and no source and leaves rowCount untouched; an empty-after-trim
    // input is a no-op. A slug that is already open selects the existing
    // tab (P-11 — a re-entrant Enter storm can never mint a duplicate tab
    // or leak a second source for one channel).
    Q_INVOKABLE bool openChannel(const QString &rawSlug);
    // 05-22 (D5-24): QML cannot call the default-argument rowCount override, so
    // the Network page reads the open-tab count through this zero-argument seam.
    // Purely a projection: no model state changes.
    Q_INVOKABLE int openTabCount() const;
    // T-02-02: synchronous disposal — the row's whole object tree dies
    // before rowsRemoved lands; every other row's source is untouched.
    Q_INVOKABLE void closeRow(int row);
    // Selection by row identity (the active flag rides the row itself, so
    // moveRows can never strand or re-point the selection).
    Q_INVOKABLE void select(int row);
    Q_INVOKABLE void clearUnread(int row);
    // D2-06 (02-01 Task 3): the process-level focus authority, driven from
    // Application's QGuiApplication::applicationStateChanged wiring. While
    // true, the ACTIVE row skips unread accrual (the user is looking at
    // it); background rows accrue regardless. Default false — an embedding
    // that never wires focus state fails toward over-accrual, never toward
    // a silent badge.
    void setWindowFocused(bool focused);
    // 05-06 (MENT-01, D5-12/D5-13): the ONE injected audio request. Every
    // qualifying Live mention invokes it with the row's slug — but ONLY while
    // the user is away: the mentioning row is not active, or the whole window
    // is unfocused. `row.active` and `windowFocused_` are the only authorities;
    // no QML focus state is introduced, no burst is coalesced, and a row that
    // was closed (or a stale source) never calls. The audio owner stays outside
    // this model (Application owns the single MentionChime).
    void setMentionAlertHandler(std::function<void(const QString &slug)> handler);
    // D-17/D-18 routing: true starts the sink on EVERY row's source (and
    // openChannel applies it to sources opened later); false stops every
    // row. Returns false when any source refuses — the model rolls back so
    // no tab keeps a half-open sink, and the caller reverts the switch.
    Q_INVOKABLE bool setRawFrameRecordingEnabled(bool enabled);

    // 05-08 (D5-21): the exact workspace projection the persistence write
    // consumes — row order is tab order, never a set.
    QStringList openSlugs() const;
    // Suppresses ONLY the tabsChanged notification (never the behavior), so
    // Application's restore/rebuild writes the final list once instead of one
    // intermediate write per opened tab.
    void setPersistenceSuspended(bool suspended);
    // One-shot: marks the launch restore (or smoke launch) finished and, on
    // the first call only, notifies the shell that the empty-state focus claim
    // may now run.
    Q_INVOKABLE void completeLaunchRestore();
    bool launchRestoreComplete() const { return launchRestoreComplete_; }
    // 05-08 (D5-21/D5-22): rebuild every row through the normal open path.
    // Captures ordered slugs/active, suspends persistence, closes every row
    // from the end (each source is stopped and disposed — never reused),
    // reopens through the injected factory, restores the active slug, then
    // resumes persistence and publishes ONE coherent notification. Returns
    // true when every captured slug reopened in the same order/active slot.
    bool reopenAll();

    QString activeSlug() const;
    int activeRow() const;
    // 04-02 (SEND-02), corrected in 04-UAT: the composer's send target — the
    // ACTIVE row's source, or nullptr when no row is active. A live pointer
    // into the registry's own ownership; the source outlives any use because
    // closing a row is the only disposal.
    //
    // This is a NOTIFY-ing property, never a Q_INVOKABLE: QML cannot track
    // dependencies inside a method call, so the previous invokable form was
    // evaluated once at load and froze the composer's binding at nullptr.
    // The property notifies whenever the active row changes (open, select,
    // close-the-active-row); a change to the set of rows can only move the
    // target together with the active row, because a source object is
    // created and destroyed with its row.
    ChatSource *activeSource() const;
    bool rawFrameRecordingEnabled() const { return rawFrameRecordingEnabled_; }

    // Pitfall-6 teardown helper: stop() on every tab's source (each
    // implementation's stop() is idempotent) — Application calls this from
    // aboutToQuit BEFORE the QSettings sync.
    void stopAll();

    // 04-05 (SEND-02 amendment): hand every row's source to an observer. The
    // composition root uses this to re-apply a late-arriving identity (a
    // sign-in while a channel is already open) without this model ever
    // including kick/ — it only forwards the base ChatSource pointer.
    void forEachSource(const std::function<void(ChatSource *)> &fn) const;

signals:
    void activeSlugChanged();
    void activeRowChanged();
    // 04-UAT: the bindable send target. It always travels with
    // activeRowChanged — publishActiveChange() is the single emitter.
    void activeSourceChanged();
    // D2-03 write path: a row's FIRST Connected hands its slug to
    // ThemeController::saveLastChannel; a lookup-failed row never emits.
    void channelConnected(const QString &slug);
    void rawFrameRecordingEnabledChanged();
    // 05-08 (D5-21): ONE notification per coherent order/active mutation
    // (open, close, move, actual selection change) — never while persistence
    // is suspended. Application writes tabs/open + tabs/active from it.
    void tabsChanged();
    // 05-08 (D5-22): fires exactly once, when the launch restore finished.
    void launchRestoreCompleteChanged();

private:
    struct Row
    {
        std::unique_ptr<ChatSource> source;
        QString slug;
        int unread = 0;
        ChatSource::State state = ChatSource::State::Idle;
        bool active = false;
        bool hasConnected = false;
    };

    void connectRow(int row);
    void onRowStateChanged(ChatSource *source, ChatSource::State newState);
    // 04-UAT: the ONE place the active-row trio is emitted, so the property
    // notification can never drift from the row notification it depends on.
    void publishActiveChange();
    // 05-08: the selection body with an explicit publish switch, so a
    // composite mutation (open, close-the-active-row, reopenAll) emits one
    // notification instead of two.
    void selectInternal(int row, bool publish);
    // 05-08: the single guarded emitter — suspension silences it.
    void notifyTabsChanged();
    int rowForSource(const ChatSource *source) const;
    void assertGuiThread() const;

    SourceFactory factory_;
    std::vector<Row> rows_;
    bool rawFrameRecordingEnabled_ = false;
    bool windowFocused_ = false;
    // 05-08: persistence suspension and one-shot launch readiness.
    bool persistenceSuspended_ = false;
    bool launchRestoreComplete_ = false;
    // 05-06: empty means mention audio is unattached (tests, headless owners).
    std::function<void(const QString &)> mentionAlertHandler_;
};

} // namespace whisper
