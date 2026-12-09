#include "app/TabListModel.h"

#include <QCoreApplication>
#include <QDebug>
#include <QRegularExpression>
#include <QThread>

#include <algorithm>
#include <iterator>

namespace whisper {

namespace {
// The Phase 1 CONN-01 channel-name rule, enforced at the registry seam so
// neither the QML add field nor a corrupt stored-slug relaunch can cross it.
const QRegularExpression &slugRule()
{
    static const QRegularExpression rule(QStringLiteral("^[a-z0-9_-]+$"));
    return rule;
}

// The badge renders anything at or above this as "99+" (02-01 Task 3) —
// the counter saturates here and stays sticky.
constexpr int kUnreadCap = 100;
} // namespace

TabListModel::TabListModel(SourceFactory factory, QObject *parent)
    : QAbstractListModel(parent)
    , factory_(std::move(factory))
{
}

TabListModel::~TabListModel()
{
    // Pitfall 6 for the whole registry: every tab's source must be stopped
    // before it dies (each stop() is idempotent, so a second call after
    // Application's explicit teardown stopAll() is a no-op).
    stopAll();
}

int TabListModel::rowCount(const QModelIndex &parent) const
{
    if (parent.isValid()) {
        return 0;
    }
    return (int)rows_.size();
}

int TabListModel::openTabCount() const
{
    return rowCount();
}

QVariant TabListModel::data(const QModelIndex &index, int role) const
{
    if (index.row() < 0 || index.row() >= (int)rows_.size() || index.column() != 0) {
        return {};
    }
    const Row &row = rows_[(size_t)index.row()];

    switch (role) {
    case SourceRole:
        return QVariant::fromValue(row.source.get());
    case SlugRole:
        return row.slug;
    case StateRole:
        return (int)row.state;
    case UnreadRole:
        return row.unread;
    case ActiveRole:
        return row.active;
    // 05-15 (D5-07): the status projection is read straight off the row's
    // own source — the registry never caches a second copy that could drift
    // from the single ChatSource::statusChanged signal.
    case StatusKnownRole:
        return row.source->statusKnown();
    case LiveRole:
        return row.source->isLive();
    case ViewersRole:
        return row.source->viewersCompact();
    case TitleRole:
        return row.source->streamTitle();
    case ExactViewersRole:
        return row.source->viewerCount();
    default:
        return {};
    }
}

QHash<int, QByteArray> TabListModel::roleNames() const
{
    return {
        {SourceRole, "source"},
        {SlugRole, "slug"},
        {StateRole, "state"},
        {UnreadRole, "unread"},
        {ActiveRole, "active"},
        {StatusKnownRole, "statusKnown"},
        {LiveRole, "live"},
        {ViewersRole, "viewers"},
        {TitleRole, "title"},
        {ExactViewersRole, "exactViewers"},
    };
}

bool TabListModel::moveRows(const QModelIndex &sourceParent, int sourceRow, int count,
                            const QModelIndex &destinationParent, int destinationChild)
{
    assertGuiThread();
    // Flat registry: only same-parent (root) moves exist.
    if (sourceParent.isValid() || destinationParent.isValid()) {
        return false;
    }
    const int sourceLast = sourceRow + count - 1;
    if (count <= 0 || sourceRow < 0 || sourceLast >= (int)rows_.size()) {
        return false;
    }
    // Qt's same-parent rule: destinationChild must sit outside
    // [sourceFirst, sourceLast + 1] — inside it the move is a no-op.
    if (destinationChild < 0 || destinationChild > (int)rows_.size()
        || (destinationChild >= sourceRow && destinationChild <= sourceLast + 1)) {
        return false;
    }
    if (!beginMoveRows(sourceParent, sourceRow, sourceLast, destinationParent,
                       destinationChild)) {
        return false;
    }

    // destinationChild is the PRE-move insertion point (Qt's convention:
    // moving down passes finalIndex + 1, moving up passes finalIndex), so
    // the reduced-list insertion position discounts the moved rows.
    const int insertion = destinationChild > sourceLast ? destinationChild - count
                                                       : destinationChild;
    std::vector<Row> moved(std::make_move_iterator(rows_.begin() + sourceRow),
                           std::make_move_iterator(rows_.begin() + sourceRow + count));
    rows_.erase(rows_.begin() + sourceRow, rows_.begin() + sourceRow + count);
    rows_.insert(rows_.begin() + insertion,
                 std::make_move_iterator(moved.begin()),
                 std::make_move_iterator(moved.end()));
    // T-02-06: the Row structs (and with them the source pointers, slugs,
    // and the active flag) moved untouched — identity survives the reorder.
    endMoveRows();
    // 05-08 (D5-21): the stored order changed — publish it.
    notifyTabsChanged();
    return true;
}

bool TabListModel::openChannel(const QString &rawSlug)
{
    assertGuiThread();
    const QString slug = rawSlug.trimmed().toLower();
    if (slug.isEmpty()) {
        return false; // empty-after-trim: a no-op, the field keeps its affordance
    }
    if (!slugRule().match(slug).hasMatch()) {
        return false; // CONN-01: no row, no source, rowCount untouched
    }

    // P-11: resolve-by-slug de-duplication — selecting the existing tab is
    // the only effect of a duplicate open.
    for (int row = 0; row < (int)rows_.size(); ++row) {
        if (rows_[(size_t)row].slug == slug) {
            select(row);
            return true;
        }
    }

    auto source = factory_ ? factory_() : nullptr;
    if (!source) {
        return false; // T-02-01: a null factory result refuses the open
    }
    // T-02-01: every source is parented to the model; the row's unique_ptr
    // stays the single deleter (a QObject destructor deregisters it from
    // the parent's child list, so parenting + unique_ptr is single-delete
    // by construction).
    source->setParent(this);

    const int newRow = (int)rows_.size();
    beginInsertRows(QModelIndex(), newRow, newRow);
    Row &row = rows_.emplace_back();
    row.source = std::move(source);
    row.slug = slug;
    endInsertRows();

    connectRow(newRow);
    // 05-08 (D5-21): the insert and its initial selection are ONE mutation —
    // the composite publishes a single tabsChanged at the end.
    selectInternal(newRow, false); // the freshly opened tab becomes the active one

    // D-17 routing: a source opened while the sink is on joins it before
    // its first frame can slip past the corpus. A refusal invalidates the
    // all-tabs capture contract: stop every recorder (including this new row),
    // publish runtime off, and let Main route the checked durable shutdown.
    // The tab itself remains open and usable.
    if (rawFrameRecordingEnabled_
        && !rows_[(size_t)newRow].source->startRawFrameRecording()) {
        for (auto &existing : rows_) {
            existing.source->stopRawFrameRecording();
        }
        rawFrameRecordingEnabled_ = false;
        Q_EMIT rawFrameRecordingEnabledChanged();
        qWarning() << "TabListModel: raw-frame recording stopped after a new tab "
                      "could not start recording";
    }

    // The Connecting dot appears immediately — openSlug drives the seam's
    // open() contract (open supersedes any in-flight attempt).
    rows_[(size_t)newRow].source->openSlug(slug);
    notifyTabsChanged();
    return true;
}

void TabListModel::closeRow(int row)
{
    assertGuiThread();
    if (row < 0 || row >= (int)rows_.size()) {
        return;
    }
    // Pitfall 6 at the per-tab scale: stop() sets the stopping flag the
    // source's destructor asserts, so the real source cannot die from a
    // close without it. It must run while the row still exists (BEFORE
    // beginRemoveRows): stop() -> close() -> setState(Idle) emits
    // stateChanged, whose registry handler emits dataChanged for THIS row —
    // a signal only legal while the row is still in the model. stop() is
    // idempotent, so a later stopAll() at quit is a no-op.
    rows_[(size_t)row].source->stop();

    const bool wasActive = rows_[(size_t)row].active;

    beginRemoveRows(QModelIndex(), row, row);
    // T-02-02: synchronous disposal — the unique_ptr deletes the source
    // (and with it the tab's whole object tree) before rowsRemoved lands;
    // every other row's source is untouched.
    rows_.erase(rows_.begin() + row);
    endRemoveRows();

    if (wasActive) {
        // The closed tab was active: hand activity to a surviving neighbour —
        // the tab that slid into its place, clamped to the last row. The
        // removal + handover is ONE mutation, so the nested selection change
        // must not publish a second notification.
        if (!rows_.empty()) {
            selectInternal(qMin(row, (int)rows_.size() - 1), false);
        } else {
            // No row left: the target is nullptr, and the composer must hear
            // it (04-UAT — the binding needs a notification, not a re-read).
            publishActiveChange();
        }
    }
    // 05-08 (D5-21): closing any row (active or not) changes the stored
    // order — publish exactly once.
    notifyTabsChanged();
}

void TabListModel::select(int row)
{
    selectInternal(row, true);
}

void TabListModel::selectInternal(int row, bool publish)
{
    assertGuiThread();
    if (row < 0 || row >= (int)rows_.size()) {
        return;
    }
    const int previous = activeRow();
    if (previous == row) {
        return; // already active — nothing to notify
    }
    if (previous >= 0) {
        rows_[(size_t)previous].active = false;
        const QModelIndex oldIdx = index(previous, 0);
        Q_EMIT dataChanged(oldIdx, oldIdx, {ActiveRole});
    }
    rows_[(size_t)row].active = true;
    const QModelIndex newIdx = index(row, 0);
    Q_EMIT dataChanged(newIdx, newIdx, {ActiveRole});
    publishActiveChange();
    if (publish) {
        // 05-08 (D5-21): the stored active slug changed.
        notifyTabsChanged();
    }
}

void TabListModel::publishActiveChange()
{
    // 04-UAT: activeSource is the composer's BINDING (QML cannot track a
    // Q_INVOKABLE), so every notification path names it explicitly. The trio
    // travels together: a row is active, has a slug, and owns its source.
    Q_EMIT activeRowChanged();
    Q_EMIT activeSlugChanged();
    Q_EMIT activeSourceChanged();
}

void TabListModel::clearUnread(int row)
{
    assertGuiThread();
    if (row < 0 || row >= (int)rows_.size() || rows_[(size_t)row].unread == 0) {
        return;
    }
    rows_[(size_t)row].unread = 0;
    const QModelIndex idx = index(row, 0);
    Q_EMIT dataChanged(idx, idx, {UnreadRole});
}

void TabListModel::setWindowFocused(bool focused)
{
    assertGuiThread();
    const bool wasFocused = windowFocused_;
    windowFocused_ = focused;
    // Returning to a focused window means the active tab is on screen and has
    // been read: clear any unread it accrued while the window was unfocused.
    if (focused && !wasFocused) {
        clearUnread(activeRow());
    }
}

void TabListModel::setMentionAlertHandler(std::function<void(const QString &)> handler)
{
    assertGuiThread();
    mentionAlertHandler_ = std::move(handler);
}

bool TabListModel::setRawFrameRecordingEnabled(bool enabled)
{
    assertGuiThread();
    if (enabled == rawFrameRecordingEnabled_) {
        return true; // idempotent (D-18's re-enterable toggle)
    }
    if (!enabled) {
        for (auto &row : rows_) {
            row.source->stopRawFrameRecording();
        }
        rawFrameRecordingEnabled_ = false;
        Q_EMIT rawFrameRecordingEnabledChanged();
        return true;
    }
    bool allStarted = true;
    for (auto &row : rows_) {
        if (!row.source->startRawFrameRecording()) {
            allStarted = false;
        }
    }
    if (!allStarted) {
        // Roll back: no tab keeps a half-open sink (D-17's rule) — the
        // refusal is surfaced by the caller's switch revert.
        for (auto &row : rows_) {
            row.source->stopRawFrameRecording();
        }
        return false;
    }
    rawFrameRecordingEnabled_ = true;
    Q_EMIT rawFrameRecordingEnabledChanged();
    return true;
}

void TabListModel::stopAll()
{
    assertGuiThread();
    for (auto &row : rows_) {
        row.source->stop();
    }
}

void TabListModel::forEachSource(const std::function<void(ChatSource *)> &fn) const
{
    if (!fn) {
        return;
    }
    for (const auto &row : rows_) {
        fn(row.source.get());
    }
}

QString TabListModel::activeSlug() const
{
    const int row = activeRow();
    return row < 0 ? QString() : rows_[(size_t)row].slug;
}

int TabListModel::activeRow() const
{
    for (int row = 0; row < (int)rows_.size(); ++row) {
        if (rows_[(size_t)row].active) {
            return row;
        }
    }
    return -1;
}

ChatSource *TabListModel::activeSource() const
{
    const int row = activeRow();
    return row < 0 ? nullptr : rows_[(size_t)row].source.get();
}

QStringList TabListModel::openSlugs() const
{
    QStringList slugs;
    slugs.reserve((int)rows_.size());
    for (const auto &row : rows_) {
        slugs.append(row.slug);
    }
    return slugs;
}

void TabListModel::setPersistenceSuspended(bool suspended)
{
    persistenceSuspended_ = suspended;
}

void TabListModel::notifyTabsChanged()
{
    if (!persistenceSuspended_) {
        Q_EMIT tabsChanged();
    }
}

void TabListModel::completeLaunchRestore()
{
    if (launchRestoreComplete_) {
        return; // one-shot: duplicate calls notify nothing
    }
    launchRestoreComplete_ = true;
    Q_EMIT launchRestoreCompleteChanged();
}

bool TabListModel::reopenAll()
{
    assertGuiThread();
    const QStringList slugs = openSlugs();
    const QString active = activeSlug();
    const bool wasSuspended = persistenceSuspended_;

    // The rebuild writes ONE final state, not one per row.
    setPersistenceSuspended(true);
    for (int row = (int)rows_.size() - 1; row >= 0; --row) {
        closeRow(row); // stop() + synchronous disposal; never reused
    }

    bool allOpened = true;
    for (const QString &slug : slugs) {
        if (!openChannel(slug)) {
            allOpened = false; // captured slugs came from rows, so this is a factory refusal
        }
    }
    if (!active.isEmpty()) {
        for (int row = 0; row < (int)rows_.size(); ++row) {
            if (rows_[(size_t)row].slug == active) {
                selectInternal(row, false);
                break;
            }
        }
    }

    setPersistenceSuspended(wasSuspended);
    notifyTabsChanged();
    return allOpened && (int)rows_.size() == slugs.size();
}

void TabListModel::connectRow(int row)
{
    Row &entry = rows_[(size_t)row];
    ChatSource *source = entry.source.get();
    // T-02-04: the dot derives only from StateRole — the cached State is
    // the seam's own stateChanged signal, nothing else.
    QObject::connect(source, &ChatSource::stateChanged, this,
                     [this, source](ChatSource::State newState) {
                         onRowStateChanged(source, newState);
                     });
    // 05-15 (D5-07/T-05-41): the same ONE statusChanged signal Plan 01 emits
    // maps onto this row's five status roles in a single dataChanged — the
    // strip, the background live mark and every count/title binding update as
    // a unit, and a closed row is never touched.
    QObject::connect(source, &ChatSource::statusChanged, this, [this, source] {
        const int row = rowForSource(source);
        if (row < 0) {
            return; // the row was closed — no further observation
        }
        const QModelIndex idx = index(row, 0);
        Q_EMIT dataChanged(idx, idx,
                           {StatusKnownRole, LiveRole, ViewersRole, TitleRole,
                            ExactViewersRole});
    });
    // 05-06 (MENT-01, D5-12/D5-13): the away gate. The classification signal
    // is already exactly one per qualifying Live message (Plan 04); this is the
    // ONLY place it becomes an audio request, and the existing active flag plus
    // windowFocused_ are the only authorities. The row is resolved at signal
    // time so a closed source (rowForSource < 0) can never play and a moved
    // row still reports its own slug — never a stale index.
    QObject::connect(source->model(), &ChatMessageModel::mentionDetected, this,
                     [this, source](const QString &) {
                         const int row = rowForSource(source);
                         if (row < 0) {
                             return; // the row was closed mid-flight
                         }
                         const Row &entry = rows_[(size_t)row];
                         if (entry.active && windowFocused_) {
                             return; // D5-12: reading that tab, focused — silent
                         }
                         if (mentionAlertHandler_) {
                             mentionAlertHandler_(entry.slug);
                         }
                     });
    // 02-01 Task 3 (D2-05/D2-06): the badge counter. The seam's model owns
    // the single counting signal; the registry maps it onto THIS row's
    // unread unless the row is active while the whole window is focused
    // (the user is reading it). The sticky cap keeps the count at "99+".
    QObject::connect(source->model(), &ChatMessageModel::contentRowsInserted, this,
                     [this, source](int liveContentRows) {
                         if (liveContentRows <= 0) {
                             return;
                         }
                         const int row = rowForSource(source);
                         if (row < 0) {
                             return; // the row was closed mid-flight
                         }
                         Row &entry = rows_[(size_t)row];
                         if (entry.unread >= kUnreadCap) {
                             return; // sticky cap — no churn past "99+"
                         }
                         if (entry.active && windowFocused_) {
                             return; // D2-06: the active, focused tab never accrues
                         }
                         entry.unread = std::min(entry.unread + liveContentRows, kUnreadCap);
                         const QModelIndex idx = index(row, 0);
                         Q_EMIT dataChanged(idx, idx, {UnreadRole});
                     });
}

void TabListModel::onRowStateChanged(ChatSource *source, ChatSource::State newState)
{
    const int row = rowForSource(source);
    if (row < 0) {
        return; // the row was closed — no further observation
    }
    Row &entry = rows_[(size_t)row];
    entry.state = newState;
    const QModelIndex idx = index(row, 0);
    Q_EMIT dataChanged(idx, idx, {StateRole});

    // D2-03: exactly once per row, on the FIRST Connected only — a later
    // reconnect re-fires stateChanged(Connected) but never re-emits; Idle,
    // Connecting, Reconnecting, and Offline never emit.
    if (newState == ChatSource::State::Connected && !entry.hasConnected) {
        entry.hasConnected = true;
        Q_EMIT channelConnected(entry.slug);
    }
}

int TabListModel::rowForSource(const ChatSource *source) const
{
    for (int row = 0; row < (int)rows_.size(); ++row) {
        if (rows_[(size_t)row].source.get() == source) {
            return row;
        }
    }
    return -1;
}

void TabListModel::assertGuiThread() const
{
    // Single-threaded QML is the hot-reload-safe architecture (Pitfall 6).
    Q_ASSERT(QThread::currentThread() == QCoreApplication::instance()->thread());
}

} // namespace whisper
