#pragma once

#include "chat/ChatSource.h"

#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

namespace whisper {

// 05-34 (POLH-02 / WR-11): one immutable observation of the soak registry.
// The source pointer proves row ownership; the remaining fields are the
// non-secret state needed to explain a divergence after the process exits.
struct SoakRegistrySourceSnapshot {
    QString slug;
    QString role;
    const ChatSource *source = nullptr;
    ChatSource::State state = ChatSource::State::Idle;
    bool statusKnown = false;
    bool isLive = false;
    int rows = 0;
    qint64 liveRowsInserted = 0;
};

struct SoakRegistrySnapshot {
    QStringList openSlugs;
    QString activeSlug;
    QVector<SoakRegistrySourceSnapshot> sources;
};

inline QString normalizeSoakRegistrySlug(const QString &slug)
{
    return slug.trimmed().toLower();
}

inline QStringList normalizeSoakRegistrySlugs(const QStringList &slugs)
{
    QStringList normalized;
    normalized.reserve(slugs.size());
    for (const QString &slug : slugs) {
        normalized.append(normalizeSoakRegistrySlug(slug));
    }
    return normalized;
}

// The exact-three soak rule, shared by production and TestSoakRegistry.
// Validation is deliberately pure: it observes a snapshot and never repairs,
// selects, closes, or reopens a tab to manufacture a pass.
inline bool validateSoakRegistrySnapshot(const QStringList &expectedSlugs,
                                         const SoakRegistrySnapshot &snapshot,
                                         QString *reason)
{
    const auto fail = [reason](const QString &message) {
        if (reason) {
            *reason = message;
        }
        return false;
    };

    const QStringList expected = normalizeSoakRegistrySlugs(expectedSlugs);
    const QStringList actual = normalizeSoakRegistrySlugs(snapshot.openSlugs);
    if (expected.size() != 3) {
        return fail(QStringLiteral("expected exactly three role slugs, observed %1")
                        .arg(expected.size()));
    }
    if (actual.size() != 3) {
        return fail(QStringLiteral("expected exactly three tabs, observed %1")
                        .arg(actual.size()));
    }
    if (snapshot.sources.size() != 3) {
        return fail(QStringLiteral("expected exactly three tab sources, observed %1")
                        .arg(snapshot.sources.size()));
    }

    QSet<QString> expectedSeen;
    for (const QString &slug : expected) {
        if (expectedSeen.contains(slug)) {
            return fail(QStringLiteral("expected roles contain duplicate slug '%1'")
                            .arg(slug));
        }
        expectedSeen.insert(slug);
    }
    QSet<QString> actualSeen;
    for (const QString &slug : actual) {
        if (actualSeen.contains(slug)) {
            return fail(QStringLiteral("registry contains duplicate slug '%1'")
                            .arg(slug));
        }
        actualSeen.insert(slug);
    }

    for (int row = 0; row < snapshot.sources.size(); ++row) {
        if (snapshot.sources.at(row).source == nullptr) {
            return fail(QStringLiteral("tab %1 has no source").arg(row));
        }
    }
    if (actual != expected) {
        return fail(QStringLiteral("registry role/order mismatch: expected %1 observed %2")
                        .arg(expected.join(QLatin1Char(',')),
                             actual.join(QLatin1Char(','))));
    }

    const QString expectedActive = expected.constFirst();
    const QString actualActive = normalizeSoakRegistrySlug(snapshot.activeSlug);
    if (actualActive != expectedActive) {
        return fail(QStringLiteral("live role is not active: expected %1 observed %2")
                        .arg(expectedActive,
                             actualActive.isEmpty() ? QStringLiteral("<none>")
                                                     : actualActive));
    }
    return true;
}

// 07-03 (T-07-09): the registry-failure path prints its diagnostic and asks
// for process exit AT MOST ONCE. Keeping the latch pure lets the native suite
// pin "exactly one request" instead of inferring it from a process that dies —
// the old path could re-enter during signal dispatch or teardown.
class SoakFailureGuard
{
public:
    struct Step
    {
        bool printDiagnostics = false;
        bool requestExit = false;
    };

    // The first call claims the path; every later call is a no-op.
    Step fail()
    {
        if (reported_) {
            return {};
        }
        reported_ = true;
        return {true, true};
    }

    bool reported() const
    {
        return reported_;
    }

private:
    bool reported_ = false;
};

inline QString soakRegistryStateLabel(ChatSource::State state)
{
    switch (state) {
    case ChatSource::State::Idle:
        return QStringLiteral("Idle");
    case ChatSource::State::Connecting:
        return QStringLiteral("Connecting");
    case ChatSource::State::Connected:
        return QStringLiteral("Connected");
    case ChatSource::State::Reconnecting:
        return QStringLiteral("Reconnecting");
    case ChatSource::State::Offline:
        return QStringLiteral("Offline");
    }
    return QStringLiteral("Unknown");
}

// The exact diagnostic block a divergence prints, in the documented order:
// reason, then the four expectation/observation fields, then one row line per
// source. Pure so the field order is pinned by tests rather than assumed.
inline QStringList soakRegistryDivergenceLines(const QString &reason,
                                               const QStringList &expectedSlugs,
                                               const SoakRegistrySnapshot &snapshot)
{
    const QStringList expectedOrder = normalizeSoakRegistrySlugs(expectedSlugs);
    const QStringList actualOrder = normalizeSoakRegistrySlugs(snapshot.openSlugs);
    const QString expectedActive = expectedOrder.isEmpty()
                                       ? QStringLiteral("<none>")
                                       : expectedOrder.constFirst();
    const QString actualActive = normalizeSoakRegistrySlug(snapshot.activeSlug);

    QStringList lines;
    lines.append(
        QStringLiteral("soak: registry-divergence reason=%1").arg(reason));
    lines.append(
        QStringLiteral("soak: registry-divergence expected-order=%1 "
                       "actual-order=%2 expected-active=%3 actual-active=%4")
            .arg(expectedOrder.join(QLatin1Char(',')),
                 actualOrder.join(QLatin1Char(',')), expectedActive,
                 actualActive.isEmpty() ? QStringLiteral("<none>")
                                        : actualActive));
    for (int row = 0; row < snapshot.sources.size(); ++row) {
        const SoakRegistrySourceSnapshot &source = snapshot.sources.at(row);
        lines.append(
            QStringLiteral("soak: registry-divergence row=%1 slug=%2 role=%3 "
                           "source=%4 state=%5 statusKnown=%6 isLive=%7 rows=%8 "
                           "liveRowsInserted=%9")
                .arg(row)
                .arg(source.slug, source.role,
                     source.source ? QStringLiteral("present")
                                   : QStringLiteral("missing"),
                     soakRegistryStateLabel(source.state),
                     source.statusKnown ? QStringLiteral("yes")
                                        : QStringLiteral("no"),
                     source.isLive ? QStringLiteral("yes")
                                   : QStringLiteral("no"))
                .arg(source.rows)
                .arg(source.liveRowsInserted));
    }
    return lines;
}

} // namespace whisper
