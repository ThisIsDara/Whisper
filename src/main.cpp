#include "app/Application.h"

#include "BuildVersion.h"
#include "auth/AuthController.h"
#include "chat/ChatMessageModel.h"
#include "diagnostics/FixtureWriter.h"
#include "emotes/EmoteCatalog.h"
#include "kick/FrameReplay.h"
#include "kick/KickChatSource.h"
#include "kick/KickRest.h"
#include "kick/KickTypes.h"
#include "kick/KickWrite.h"
#include "kick/RawFrameLog.h"
#include "util/JsonNumbers.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QGuiApplication>
#include <QIcon>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QModelIndex>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVector>

#include <cstdio>
#include <limits>
#include <utility>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {

// GUI-subsystem app: when launched from a terminal without redirection,
// attach to the parent console so the author sees the lines live. When
// stdout is already a pipe (CI/automation), the handles are left alone.
void attachToParentConsole()
{
#ifdef Q_OS_WIN
    const void *stdoutHandle = GetStdHandle(STD_OUTPUT_HANDLE);
    if (stdoutHandle == nullptr || stdoutHandle == INVALID_HANDLE_VALUE) {
        if (AttachConsole(ATTACH_PARENT_PROCESS)) {
            (void)freopen("CONOUT$", "w", stdout);
            (void)freopen("CONOUT$", "w", stderr);
        }
    }
#endif
}

void printDiagnostic(const QString &line)
{
    std::fprintf(stdout, "%s\n", qUtf8Printable(line));
    std::fflush(stdout);
}

struct StartupProfile {
    QString organizationName;
    QString applicationName;
    QString suffix;
    bool supplied = false;
};

// Profile names are registry-key components, not free-form labels. Keep only
// lowercase ASCII letters, digits, underscores and single hyphens; every run
// of other characters becomes one hyphen. The 32-character cap is applied
// after trimming so a cut cannot leave a trailing separator.
QString sanitizeProfileSuffix(const QString &raw)
{
    QString sanitized;
    sanitized.reserve(raw.size());
    for (const QChar ch : raw.toLower()) {
        const ushort code = ch.unicode();
        const bool allowed = (code >= 'a' && code <= 'z')
                             || (code >= '0' && code <= '9')
                             || ch == QLatin1Char('_') || ch == QLatin1Char('-');
        if (allowed) {
            if (ch != QLatin1Char('-') || !sanitized.endsWith(QLatin1Char('-'))) {
                sanitized.append(ch);
            }
        } else if (!sanitized.endsWith(QLatin1Char('-'))) {
            sanitized.append(QLatin1Char('-'));
        }
    }
    while (sanitized.startsWith(QLatin1Char('-'))) {
        sanitized.remove(0, 1);
    }
    sanitized = sanitized.left(32);
    while (sanitized.endsWith(QLatin1Char('-'))) {
        sanitized.chop(1);
    }
    return sanitized;
}

// Scan raw argv before QGuiApplication or any QSettings object exists. The
// returned argument list is byte-for-byte the original argv except that the
// --profile pair is removed, so Qt never sees an unknown option.
bool selectStartupProfile(int argc, char *argv[], StartupProfile *profile,
                          QVector<QByteArray> *qtArgs, QString *error)
{
    qtArgs->clear();
    if (argc > 0 && argv != nullptr) {
        qtArgs->append(QByteArray(argv[0]));
    }

    bool sawProfile = false;
    QString suffix;
    for (int i = 1; i < argc; ++i) {
        const QString arg = QString::fromLocal8Bit(argv[i]);
        if (arg != QStringLiteral("--profile")) {
            qtArgs->append(QByteArray(argv[i]));
            continue;
        }
        if (sawProfile) {
            *error = QStringLiteral("--profile may be specified only once");
            return false;
        }
        if (i + 1 >= argc) {
            *error = QStringLiteral("--profile requires a non-empty name");
            return false;
        }
        const QString value = QString::fromLocal8Bit(argv[i + 1]);
        if (value.isEmpty() || value.startsWith(QLatin1String("--"))) {
            *error = QStringLiteral("--profile requires a non-empty name that is not another flag");
            return false;
        }
        suffix = sanitizeProfileSuffix(value);
        if (suffix.isEmpty()) {
            *error = QStringLiteral("--profile name has no usable ASCII letters, digits, underscores or hyphens");
            return false;
        }
        sawProfile = true;
        profile->supplied = true;
        profile->suffix = suffix;
        ++i; // consume the value; it must not reach Qt
    }

    if (sawProfile) {
        const QString isolated = QStringLiteral("WhisperSpike-") + suffix;
        profile->organizationName = isolated;
        profile->applicationName = isolated;
    } else {
        profile->organizationName = QStringLiteral("Whisper");
        profile->applicationName = QStringLiteral("Whisper");
    }
    return true;
}

bool hasRawFlag(int argc, char *argv[], const QString &flag)
{
    for (int i = 1; i < argc; ++i) {
        if (QString::fromLocal8Bit(argv[i]) == flag) {
            return true;
        }
    }
    return false;
}

// One-line-only helper: newlines and tabs would break the single diagnostic
// line contract, so control characters become spaces before printing.
QString singleLine(const QString &text)
{
    QString flattened = text;
    flattened.replace(QLatin1Char('\r'), QLatin1Char(' '))
        .replace(QLatin1Char('\n'), QLatin1Char(' '))
        .replace(QLatin1Char('\t'), QLatin1Char(' '));
    return flattened;
}

// 05-21 (POLH-02): the tab-restore diagnostic's slug rule is the CONN-01 rule,
// validated BEFORE launch so a typo can never silently become "no row" in the
// transcript that is supposed to prove persistence.
bool isDiagnosticSlug(const QString &slug)
{
    static const QRegularExpression rule(QStringLiteral("^[a-z0-9_-]+$"));
    return !slug.isEmpty() && rule.match(slug).hasMatch();
}

// Rows of actual parsed chat (RowKind::Message) in the source's model —
// hints, system rows, and gap rows do not count as messages.
int chatMessageRows(const whisper::ChatSource *source){
    const whisper::ChatMessageModel *model = source->model();
    int count = 0;
    for (int row = 0; row < model->rowCount(); ++row) {
        if (model->data(model->index(row, 0), whisper::ChatMessageModel::RowKindRole)
                .toInt() == static_cast<int>(whisper::RowKind::Message)) {
            ++count;
        }
    }
    return count;
}

// The D-10 spike instrument (01-02 Task 3): measures THIS app's QNAM + the
// OS TLS stack (Schannel) against Kick's Cloudflare on the public v2
// lookup — never curl (a different fingerprint, a different instrument),
// never a browser. Prints ONE diagnostic line, exits 0/3/4:
//   0 = 200 with parsed ids, 3 = blocked, 4 = any other failure.
int runChannelProbe(const QString &slug)
{
    attachToParentConsole();

    const auto printLine = [](const QString &line) {
        printDiagnostic(line);
    };

    // Deterministic missing-slug path: never a network call with an empty
    // slug (the verify contract wants exit 4 and a "slug=" line here).
    if (slug.isEmpty()) {
        printLine(QStringLiteral("probe: slug=<missing> status=0 tls=ok result=missing-slug body="));
        return 4;
    }

    whisper::kick::KickRest rest;
    QEventLoop loop;
    QString line;
    int exitCode = 4;

    rest.resolveChannel(slug, [&](whisper::kick::LookupResult result) {
        if (result.has_value()) {
            const whisper::kick::ChannelIds &ids = result.value();
            exitCode = 0;
            line = QStringLiteral("probe: slug=%1 status=200 tls=ok result=user:%2 channel:%3 chatroom:%4 body=")
                       .arg(slug)
                       .arg(ids.user.value)
                       .arg(ids.channel.value)
                       .arg(ids.chatroom.value);
        } else {
            const whisper::kick::LookupError &error = result.error();
            // status 0 = transport-level: the tls= field carries the honest
            // raw detail (TLS refusal, connection kill, or local stack
            // problem) whatever the mapped reason turned out to be.
            const QString tls = error.httpStatus == 0
                                     ? singleLine(error.detail)
                                     : QStringLiteral("ok");

            switch (error.reason) {
            case whisper::kick::FailureReason::Blocked:
                exitCode = 3;
                break;
            case whisper::kick::FailureReason::NotFound:
            case whisper::kick::FailureReason::Connect:
                exitCode = 4;
                break;
            }

            const char *reasonText = error.reason == whisper::kick::FailureReason::Blocked
                    ? "blocked"
                    : (error.reason == whisper::kick::FailureReason::NotFound ? "notfound"
                                                                              : "connect");
            // The public v2 lookup carries no token or cookie — the excerpt
            // is safe by construction, and it never leaves this line.
            line = QStringLiteral("probe: slug=%1 status=%2 tls=%3 result=%4 body=%5")
                       .arg(slug)
                       .arg(error.httpStatus)
                       .arg(singleLine(tls))
                       .arg(QLatin1String(reasonText))
                       .arg(singleLine(QString::fromUtf8(error.bodyExcerpt)));
        }
        loop.quit();
    });
    loop.exec();

    printLine(line);
    return exitCode;
}

// The live end-to-end gate (01-03 Task 2): opens the REAL source headless,
// force-enables the redacted raw-frame corpus for the run (Phase 2 seeding
// — D-17's opt-in satisfied by an explicit diagnostic run, never by
// default), waits up to 120 s for the connected marker AND at least one
// parsed message, prints ONE diagnostic line, exits 0 success / 1 timeout /
// 3 lookup failure / 4 other. `record` additionally prints the corpus
// snippet listing (file path + line count + first frame).
int runLiveSmoke(const QString &slug, bool record)
{
    attachToParentConsole();

    if (slug.isEmpty()) {
        printDiagnostic(QStringLiteral("live-smoke: connected=no msgs=0 slug=<missing>"));
        return 4;
    }

    whisper::kick::KickChatSource source;

    // The corpus gate: on for the whole run, redacted at the sink (D-19).
    const QString frameDir = whisper::kick::RawFrameLog::defaultDirectory();
    if (const auto enabled = source.enableFrameRecording(); !enabled.has_value()) {
        printDiagnostic(QStringLiteral("live-smoke: raw-frame log unavailable (")
                        + singleLine(enabled.error().errorDesc)
                        + QStringLiteral(") — continuing without corpus"));
    }

    QElapsedTimer clock;
    bool sawConnected = false;
    bool sawLookupFailure = false;
    QString failedReason;
    int exitCode = 4;
    QString line;

    QObject::connect(&source, &whisper::ChatSource::stateChanged,
                     &source, [&sawConnected](whisper::ChatSource::State state) {
        if (state == whisper::ChatSource::State::Connected) {
            sawConnected = true;
        }
    });
    QObject::connect(&source, &whisper::ChatSource::lookupFailed,
                     &source, [&sawLookupFailure, &failedReason](const QString &reason) {
        sawLookupFailure = true;
        failedReason = reason;
    });

    QEventLoop loop;
    QTimer poller;
    poller.setInterval(100);
    QObject::connect(&poller, &QTimer::timeout, &loop, [&] {
        const qint64 elapsedMs = clock.elapsed();
        if (sawLookupFailure) {
            exitCode = 3;
            line = QStringLiteral("live-smoke: connected=no msgs=0 lookup=%1")
                       .arg(failedReason);
            loop.quit();
            return;
        }
        const int messages = chatMessageRows(&source);
        if (sawConnected && messages >= 1) {
            exitCode = 0;
            line = QStringLiteral("live-smoke: connected=yes msgs=%1 in %2s")
                       .arg(messages)
                       .arg(QString::number(elapsedMs / 1000.0, 'f', 1));
            loop.quit();
            return;
        }
        if (elapsedMs >= 120'000) {
            exitCode = 1;
            line = QStringLiteral("live-smoke: connected=%1 msgs=%2 in %3s")
                       .arg(sawConnected ? QStringLiteral("yes") : QStringLiteral("no"))
                       .arg(messages)
                       .arg(QString::number(elapsedMs / 1000.0, 'f', 1));
            loop.quit();
        }
    });

    clock.start();
    source.openSlug(slug);
    poller.start();
    loop.exec();
    poller.stop();

    printDiagnostic(line);

    if (record) {
        // The corpus snippet listing: path, line count, first frame —
        // already redacted on disk by the sink (D-19).
        const QString filePath = frameDir + QStringLiteral("/frames.jsonl");
        int lines = 0;
        QString firstFrame;
        QFile file(filePath);
        if (file.open(QIODevice::ReadOnly | QIODevice::Text)) {
            while (!file.atEnd()) {
                const QString raw = QString::fromUtf8(file.readLine().trimmed());
                if (raw.isEmpty()) {
                    continue;
                }
                if (lines == 0) {
                    firstFrame = raw;
                }
                ++lines;
            }
            file.close();
        }
        printDiagnostic(QStringLiteral("live-smoke-record: file=%1 lines=%2 first=%3")
                            .arg(filePath)
                            .arg(lines)
                            .arg(singleLine(firstFrame).left(120)));
    }

    // The Pitfall-6 discipline, identical to the app teardown path: stop()
    // BEFORE the stack unwinds the source (the dtor asserts it).
    source.stop();
    return exitCode;
}

// The close-stress ritual (01-03 Task 3, Pitfall 6): N open→connect→close
// cycles at staggered post-marker delays (0/50/100/300/1000 ms), with every
// third cycle aborting DURING negotiation (~100 ms after open — lookup,
// descriptor, JWT, or socket connect in flight). Completing the loop IS the
// crash-freedom proof: a teardown race would kill the process mid-cycle and
// this line would never print. Exits 0 when all cycles complete.
int runStressClose(const QString &slug, int cycles)
{
    attachToParentConsole();

    if (slug.isEmpty()) {
        printDiagnostic(QStringLiteral("stress-close: cycles=0 slug=<missing>"));
        return 4;
    }

    whisper::kick::KickChatSource source;

    static constexpr int kPostMarkerDelaysMs[] = {0, 50, 100, 300, 1000};
    constexpr int kDelayCount =
        static_cast<int>(sizeof(kPostMarkerDelaysMs) / sizeof(kPostMarkerDelaysMs[0]));

    int deadlineHits = 0;
    for (int cycle = 0; cycle < cycles; ++cycle) {
        QEventLoop cycleLoop;
        QElapsedTimer clock;
        clock.start();
        bool sawConnected = false;
        bool sawFailure = false;
        bool closed = false;
        qint64 connectedAtMs = -1;
        qint64 closedAtMs = 0;

        const auto stateConnection = QObject::connect(
            &source, &whisper::ChatSource::stateChanged,
            [&clock, &sawConnected, &connectedAtMs](whisper::ChatSource::State state) {
                if (state == whisper::ChatSource::State::Connected) {
                    sawConnected = true;
                    connectedAtMs = clock.elapsed();
                }
            });
        const auto failureConnection = QObject::connect(
            &source, &whisper::ChatSource::lookupFailed,
            [&sawFailure](const QString &) { sawFailure = true; });

        source.openSlug(slug);

        // Every third cycle closes mid-negotiation; the rest close at the
        // staggered delays after the connected marker.
        const bool midNegotiation = (cycle % 3) == 2;
        const int holdMs = kPostMarkerDelaysMs[cycle % kDelayCount];

        QTimer poller;
        poller.setInterval(25);
        QObject::connect(&poller, &QTimer::timeout, &cycleLoop, [&] {
            const qint64 now = clock.elapsed();
            if (!closed) {
                if (midNegotiation && now >= 100) {
                    source.close();
                    closed = true;
                    closedAtMs = now;
                } else if (sawConnected && now - connectedAtMs >= holdMs) {
                    source.close();
                    closed = true;
                    closedAtMs = now;
                } else if (sawFailure) {
                    // The lookup ladder failed (e.g. egress-blocked): the
                    // teardown of the failure path is exactly the exercise.
                    source.close();
                    closed = true;
                    closedAtMs = now;
                } else if (now >= 8000) {
                    ++deadlineHits;
                    source.close();
                    closed = true;
                    closedAtMs = now;
                }
            } else if (now - closedAtMs >= 300) {
                // Settle window: any post-close callback lands here.
                poller.stop();
                cycleLoop.quit();
            }
        });
        poller.start();
        cycleLoop.exec();

        QObject::disconnect(stateConnection);
        QObject::disconnect(failureConnection);
    }

    printDiagnostic(QStringLiteral("stress-close: cycles=%1 completed=%2 deadline=%3 "
                                  "crashes=0 (completing the loop is the proof)")
                        .arg(cycles)
                        .arg(cycles)
                        .arg(deadlineHits));
    source.stop();
    return 0;
}

// The CONN-02 live lifecycle gate (01-04 Task 1): the REAL source headless
// with the refresh ttl INJECTED short (30 s → the refresh timer arms at
// ~20 s), then held until the refresh round-trip has provably kept the
// session alive PAST the natural expiry (≥ 2 × injected ttl = 60 s with
// the chip still Connected). Success prints refresh=ok connected=yes;
// the corpus stays force-enabled for the run. Exits 0 refresh-proved /
// 1 deadline (180 s) / 3 lookup failure / 4 missing slug.
int runLifecycleSmoke(const QString &slug)
{
    attachToParentConsole();

    if (slug.isEmpty()) {
        printDiagnostic(QStringLiteral("lifecycle-smoke: refresh=no connected=no slug=<missing>"));
        return 4;
    }

    whisper::kick::KickChatSource source;

    // The corpus gate: on for the whole run, redacted at the sink (D-19).
    if (const auto enabled = source.enableFrameRecording(); !enabled.has_value()) {
        printDiagnostic(QStringLiteral("lifecycle-smoke: raw-frame log unavailable (")
                        + singleLine(enabled.error().errorDesc)
                        + QStringLiteral(") — continuing without corpus"));
    }

    // The dev seam: inject the short ttl the refresh timer arms from —
    // the live refresh round-trip is provable in ~60 s, not 45 minutes
    // (the transport logs the override loudly every time it arms).
    static constexpr qint64 kInjectedTtlSeconds = 30;
    source.setRefreshTtlOverrideSeconds(kInjectedTtlSeconds);

    QElapsedTimer clock;
    bool sawConnected = false;
    bool sawRefresh = false;
    bool sawLookupFailure = false;
    QString failedReason;
    int exitCode = 4;
    QString line;

    QObject::connect(&source, &whisper::ChatSource::stateChanged,
                     &source, [&sawConnected](whisper::ChatSource::State state) {
        if (state == whisper::ChatSource::State::Connected) {
            sawConnected = true;
        }
    });
    QObject::connect(&source, &whisper::kick::KickChatSource::sessionRefreshed,
                     &source, [&sawRefresh] { sawRefresh = true; });
    QObject::connect(&source, &whisper::ChatSource::lookupFailed,
                     &source, [&sawLookupFailure, &failedReason](const QString &reason) {
        sawLookupFailure = true;
        failedReason = reason;
    });

    QEventLoop loop;
    QTimer poller;
    poller.setInterval(100);
    QObject::connect(&poller, &QTimer::timeout, &loop, [&] {
        const qint64 elapsedMs = clock.elapsed();
        const QString at = QString::number(elapsedMs / 1000.0, 'f', 1);
        if (sawLookupFailure) {
            exitCode = 3;
            line = QStringLiteral("lifecycle-smoke: lookup=%1").arg(failedReason);
            loop.quit();
            return;
        }
        if (sawConnected && sawRefresh && elapsedMs >= 2 * kInjectedTtlSeconds * 1000
            && source.state() == whisper::ChatSource::State::Connected) {
            // The session SURVIVED its own token expiry: the refresh
            // round-trip fired, the server accepted it, and the chip
            // never left Connected — no zombie, no reconnect storm.
            exitCode = 0;
            line = QStringLiteral("lifecycle-smoke: refresh=ok connected=yes at %1s")
                       .arg(at);
            loop.quit();
            return;
        }
        if (elapsedMs >= 180'000) {
            exitCode = 1;
            line = QStringLiteral("lifecycle-smoke: refresh=%1 connected=%2 at %3s")
                       .arg(sawRefresh ? QStringLiteral("ok") : QStringLiteral("no"))
                       .arg(sawConnected ? QStringLiteral("yes") : QStringLiteral("no"))
                       .arg(at);
            loop.quit();
        }
    });

    clock.start();
    source.openSlug(slug);
    poller.start();
    loop.exec();
    poller.stop();

    printDiagnostic(line);

    // The Pitfall-6 discipline, identical to every harness here.
    source.stop();
    return exitCode;
}

// 02-08: the offline replay harness. Feeds a captured RawFrameLog JSONL
// corpus through the production handleLine dispatch (no socket, no second
// parser) and prints ONE tally line. Exit 0 = a GiftedSub AND a Host row
// landed, 6 = events but incomplete, 5 = no event rows, 4 = missing/unreadable
// file, 7 = recv frames produced no rows (a distinct no-rows-settled verdict).
int runFrameReplay(const QString &path)
{
    attachToParentConsole();

    QFile probe(path);
    if (path.isEmpty() || !probe.open(QIODevice::ReadOnly)) {
        printDiagnostic(QStringLiteral("replay: file=<missing>"));
        return 4;
    }
    probe.close();

    whisper::kick::ReplaySource source;
    const whisper::kick::FrameReplayTally tally =
        whisper::kick::replayFrameFile(path, source);

    // 02-10 / IN-02: recv frames that produce NO inserted row get their own
    // verdict — never the dry-window exit 5, which would hide a broken settle.
    if (tally.settleProducedNoRows) {
        printDiagnostic(QStringLiteral("replay: recv=%1 inserted=0 result=no-rows-settled file=%2")
                            .arg(tally.recvFrames)
                            .arg(path));
        source.stop();
        return 7;
    }

    printDiagnostic(QStringLiteral("replay: recv=%1 events=%2 sub=%3 giftedsub=%4 host=%5 bad=%6 file=%7")
                        .arg(tally.recvFrames)
                        .arg(tally.eventRows)
                        .arg(tally.subRows)
                        .arg(tally.giftedSubRows)
                        .arg(tally.hostRows)
                        .arg(tally.badRecords)
                        .arg(path));

    // Read the tally before stop(): stop() clears the model.
    source.stop();
    if (tally.giftedSubRows >= 1 && tally.hostRows >= 1) {
        return 0;
    }
    if (tally.eventRows > 0) {
        return 6;
    }
    return 5;
}

// 02-08: bounded LIVE capture. Opens one real session with raw-frame
// recording on, watches rowsInserted for a GiftedSub row and a Host row, and
// exits as soon as both land (0) or the 250 ms poller sees the window close
// dry (5).
// Exit 3 = lookup failure, 4 = missing slug / unusable recording sink. The
// corpus is recorded for the whole window and stop() runs on every path.
int runCaptureEvents(const QString &slug, int seconds)
{
    attachToParentConsole();

    if (slug.isEmpty()) {
        printDiagnostic(QStringLiteral("capture-events: slug=<missing>"));
        return 4;
    }

    whisper::kick::KickChatSource source;

    // Recording starts BEFORE openSlug — a capture without a corpus is
    // pointless. Stop the source on this early-exit path too (Pitfall 6).
    if (const auto enabled = source.enableFrameRecording(); !enabled.has_value()) {
        printDiagnostic(QStringLiteral("capture-events: recording-unavailable slug=%1 detail=%2")
                            .arg(slug, singleLine(enabled.error().errorDesc)));
        source.stop();
        return 4;
    }

    bool sawLookupFailure = false;
    QString failedReason;
    QObject::connect(&source, &whisper::ChatSource::lookupFailed,
                     &source, [&sawLookupFailure, &failedReason](const QString &reason) {
        sawLookupFailure = true;
        failedReason = reason;
    });

    QElapsedTimer clock;
    QEventLoop loop;
    QTimer poller;
    poller.setInterval(250);
    bool sawGifted = false;
    bool sawHost = false;
    QString line;
    int exitCode = 5;

    // 02-10 / WR-02: sightings come from rowsInserted, NOT a per-poll walk of
    // a model that may already have trimmed the event row. The 250 ms poller
    // below only reads these two booleans. &source is the context, so the
    // hook dies with the source on every exit path.
    whisper::ChatMessageModel *eventModel = source.model();
    QObject::connect(eventModel, &QAbstractItemModel::rowsInserted, &source,
                     [eventModel, &sawGifted, &sawHost](const QModelIndex &,
                                                       int first, int last) {
        for (int row = first; row <= last; ++row) {
            const QModelIndex index = eventModel->index(row, 0);
            if (eventModel->data(index, whisper::ChatMessageModel::RowKindRole).toInt()
                != static_cast<int>(whisper::RowKind::Event)) {
                continue;
            }
            const int event =
                eventModel->data(index, whisper::ChatMessageModel::EventKindRole).toInt();
            if (event == static_cast<int>(whisper::EventKind::GiftedSub)) {
                sawGifted = true;
            } else if (event == static_cast<int>(whisper::EventKind::Host)) {
                sawHost = true;
            }
        }
    });

    QObject::connect(&poller, &QTimer::timeout, &loop, [&] {
        const qint64 elapsedMs = clock.elapsed();
        const QString at = QString::number(elapsedMs / 1000.0, 'f', 1);
        const auto yesNo = [](bool value) {
            return value ? QStringLiteral("yes") : QStringLiteral("no");
        };
        if (sawLookupFailure) {
            exitCode = 3;
            line = QStringLiteral("capture-events: slug=%1 lookup=%2 at=%3s")
                       .arg(slug, singleLine(failedReason), at);
            loop.quit();
            return;
        }

        if (sawGifted && sawHost) {
            exitCode = 0;
            line = QStringLiteral("capture-events: slug=%1 gifted=%2 host=%3 at=%4s")
                       .arg(slug, yesNo(sawGifted), yesNo(sawHost), at);
            loop.quit();
            return;
        }
        if (elapsedMs >= static_cast<qint64>(seconds) * 1000LL) {
            exitCode = 5;
            line = QStringLiteral("capture-events: slug=%1 gifted=%2 host=%3 at=%4s result=dry")
                       .arg(slug, yesNo(sawGifted), yesNo(sawHost), at);
            loop.quit();
        }
    });

    clock.start();
    source.openSlug(slug);
    poller.start();
    loop.exec();
    poller.stop();

    printDiagnostic(line);
    // The Pitfall-6 discipline — stop() on every exit path.
    source.stop();
    return exitCode;
}

// ── 04-02: the authenticated protocol freeze ─────────────────────────────
// The shared writer redacts and validates every byte in memory before opening
// a destination; a fixture that would carry a token, an Authorization value,
// a JWT, or an e-mail never reaches disk (T-04-14 / CR-04).

QJsonValue redactedBodyValue(const QByteArray &body)
{
    return whisper::diagnostics::FixtureWriter::redactedBodyValue(body);
}

bool writeFixture(const QString &dirPath, const QString &name, const QJsonObject &root,
                  QString *errorText)
{
    return whisper::diagnostics::FixtureWriter::writeFixture(dirPath, name, root, errorText);
}

// First user id in a users document: the self-profile answer is a `data`
// array (0..1 entries); tolerate an object too.
qint64 firstUserId(const QByteArray &body)
{
    const QJsonDocument document = QJsonDocument::fromJson(body);
    if (!document.isObject()) {
        return 0;
    }
    const QJsonValue data = document.object().value(QStringLiteral("data"));
    QJsonObject user;
    if (data.isArray()) {
        user = data.toArray().first().toObject();
    } else if (data.isObject()) {
        user = data.toObject();
    }
    const QJsonValue id = user.value(QStringLiteral("user_id"));
    return whisper::jsonInteger(id).value_or(0);
}

// The username in a users document: the channel-users follow route is keyed by
// name, not id. Official /users calls the field `name`; accept `username` too.
QString firstUserName(const QByteArray &body)
{
    const QJsonDocument document = QJsonDocument::fromJson(body);
    if (!document.isObject()) {
        return {};
    }
    const QJsonValue data = document.object().value(QStringLiteral("data"));
    QJsonObject user;
    if (data.isArray()) {
        user = data.toArray().first().toObject();
    } else if (data.isObject()) {
        user = data.toObject();
    }
    QString name = user.value(QStringLiteral("name")).toString();
    if (name.isEmpty()) {
        name = user.value(QStringLiteral("username")).toString();
    }
    return name;
}

// Does the document itself carry this top-level key? Presence is what proves a
// field name (the value may legitimately be empty for a non-follower).
bool hasTopLevelField(const QByteArray &body, const QString &field)
{
    const QJsonDocument document = QJsonDocument::fromJson(body);
    return document.isObject() && document.object().contains(field);
}

// Recursively find the first object key naming a follow/since field — the
// honest "does this document already answer follow age?" inspection.
QString followFieldIn(const QJsonValue &value)
{
    if (value.isObject()) {
        const QJsonObject object = value.toObject();
        for (auto it = object.begin(); it != object.end(); ++it) {
            const QString lowered = it.key().toLower();
            if (lowered.contains(QStringLiteral("follow"))
                || lowered.contains(QStringLiteral("since"))) {
                return it.key();
            }
            const QString nested = followFieldIn(it.value());
            if (!nested.isEmpty()) {
                return nested;
            }
        }
    } else if (value.isArray()) {
        for (const QJsonValue &item : value.toArray()) {
            const QString nested = followFieldIn(item);
            if (!nested.isEmpty()) {
                return nested;
            }
        }
    }
    return {};
}

int runFreezeWrite(const QString &slug, const QString &username)
{
    attachToParentConsole();
    if (slug.isEmpty()) {
        printDiagnostic(QStringLiteral("freeze-write: slug=<missing>"));
        return 4;
    }

    auto *auth = whisper::auth::AuthController::instance();
    auth->restore();
    if (!auth->signedIn() || auth->accessToken().isEmpty()) {
        printDiagnostic(QStringLiteral(
            "freeze-write: signed-in=no — sign in to the app first, then retry"));
        return 6;
    }

    // (0) The broadcaster id a user send needs, from the public read path.
    qint64 broadcasterUserId = 0;
    {
        whisper::kick::KickRest rest;
        QEventLoop loop;
        rest.resolveChannel(slug, [&broadcasterUserId, &loop](
                                    whisper::kick::LookupResult result) {
            if (result.has_value()) {
                broadcasterUserId = result->user.value;
            }
            loop.quit();
        });
        loop.exec();
        rest.close();
    }
    if (broadcasterUserId <= 0) {
        printDiagnostic(QStringLiteral("freeze-write: slug=%1 lookup=no").arg(slug));
        return 3;
    }

    whisper::kick::KickWrite write;
    write.setTokenProvider([auth] { return auth->accessToken(); });

    const auto capture = [&write](
                             const std::function<void(
                                 whisper::kick::KickWrite::CaptureCallback)> &start) {
        QEventLoop loop;
        whisper::kick::KickWrite::CaptureResponse response;
        start([&response, &loop](whisper::kick::KickWrite::CaptureResponse result) {
            response = std::move(result);
            loop.quit();
        });
        loop.exec();
        return response;
    };

    const QString dirPath = qEnvironmentVariableIsSet("WHISPER_FIXTURE_DIR")
        ? qEnvironmentVariable("WHISPER_FIXTURE_DIR")
        : QDir::currentPath() + QStringLiteral("/src/tests/fixtures/phase4");
    if (!QDir().mkpath(dirPath)) {
        printDiagnostic(QStringLiteral("freeze-write: cannot create %1").arg(dirPath));
        return 8;
    }

    bool coreLanded = true;
    QString errorText;

    // (a) self profile.
    const auto self = capture([&write](whisper::kick::KickWrite::CaptureCallback done) {
        write.captureSelfProfile(std::move(done));
    });
    const qint64 selfId = firstUserId(self.body);
    printDiagnostic(QStringLiteral("freeze-write: a=users status=%1 id=%2")
                        .arg(self.status)
                        .arg(selfId > 0 ? QStringLiteral("yes") : QStringLiteral("no")));
    coreLanded = coreLanded && self.status > 0;

    // (b) the one real send — short, innocuous, no mentions.
    const QString probe = QStringLiteral("whisper protocol probe");
    const auto send = capture([&write, broadcasterUserId, &probe](
                                  whisper::kick::KickWrite::CaptureCallback done) {
        write.captureSend(probe, whisper::kick::UserId{broadcasterUserId}, std::move(done));
    });
    const auto receipt = whisper::kick::KickWrite::parseSendResponse(send.body);
    printDiagnostic(QStringLiteral("freeze-write: b=send status=%1 is_sent=%2")
                        .arg(send.status)
                        .arg(receipt.has_value() ? QStringLiteral("yes") : QStringLiteral("no")));
    coreLanded = coreLanded && send.status > 0;
    if (!receipt.has_value()) {
        coreLanded = false;
    }
    {
        QJsonObject root;
        root.insert(QStringLiteral("request"),
                    QJsonObject{{QStringLiteral("method"), QStringLiteral("POST")},
                                {QStringLiteral("path"), QStringLiteral("/public/v1/chat")}});
        root.insert(QStringLiteral("status"), send.status);
        root.insert(QStringLiteral("body"), redactedBodyValue(send.body));
        if (!writeFixture(dirPath, QStringLiteral("send-ok.json"), root, &errorText)) {
            printDiagnostic(QStringLiteral("freeze-write: redaction=failed %1").arg(errorText));
            return 7;
        }
    }

    // (c) the authenticated channel /me route.
    const auto me = capture([&write, &slug](whisper::kick::KickWrite::CaptureCallback done) {
        write.captureMe(slug, std::move(done));
    });
    printDiagnostic(QStringLiteral("freeze-write: c=me status=%1").arg(me.status));
    coreLanded = coreLanded && me.status > 0;
    const QString meFollowField = followFieldIn(redactedBodyValue(me.body));
    {
        QJsonObject root;
        root.insert(QStringLiteral("request"),
                    QJsonObject{{QStringLiteral("method"), QStringLiteral("GET")},
                                {QStringLiteral("path"),
                                 QStringLiteral("/api/v2/channels/%1/me").arg(slug)}});
        root.insert(QStringLiteral("status"), me.status);
        root.insert(QStringLiteral("body"), redactedBodyValue(me.body));
        if (!writeFixture(dirPath, QStringLiteral("me.json"), root, &errorText)) {
            printDiagnostic(QStringLiteral("freeze-write: redaction=failed %1").arg(errorText));
            return 7;
        }
    }

    // (d) token introspection.
    const auto introspect = capture(
        [&write](whisper::kick::KickWrite::CaptureCallback done) {
            write.captureIntrospect(std::move(done));
        });
    printDiagnostic(QStringLiteral("freeze-write: d=introspect status=%1")
                        .arg(introspect.status));
    coreLanded = coreLanded && introspect.status > 0;
    {
        QJsonObject root;
        root.insert(QStringLiteral("request"),
                    QJsonObject{{QStringLiteral("method"), QStringLiteral("POST")},
                                {QStringLiteral("path"),
                                 QStringLiteral("/oauth/token/introspect")}});
        root.insert(QStringLiteral("status"), introspect.status);
        root.insert(QStringLiteral("body"), redactedBodyValue(introspect.body));
        if (!writeFixture(dirPath, QStringLiteral("introspect.json"), root, &errorText)) {
            printDiagnostic(QStringLiteral("freeze-write: redaction=failed %1").arg(errorText));
            return 7;
        }
    }

    // (e) users BY explicit id — a different document from the self-profile.
    qint64 byIdTarget = selfId > 0 ? selfId : broadcasterUserId;
    const auto byId = capture([&write, byIdTarget](
                                  whisper::kick::KickWrite::CaptureCallback done) {
        write.captureUserById(byIdTarget, std::move(done));
    });
    printDiagnostic(QStringLiteral("freeze-write: e=users-by-id status=%1").arg(byId.status));
    coreLanded = coreLanded && byId.status > 0;
    {
        const QJsonDocument byIdDoc = QJsonDocument::fromJson(byId.body);
        const QString shape = byIdDoc.isArray()
            ? QStringLiteral("array")
            : (byIdDoc.isObject()
                   ? (byIdDoc.object().value(QStringLiteral("data")).isArray()
                          ? QStringLiteral("object.data-array")
                          : QStringLiteral("object"))
                   : QStringLiteral("non-json"));
        QJsonObject root;
        root.insert(QStringLiteral("request"),
                    QJsonObject{{QStringLiteral("method"), QStringLiteral("GET")},
                                {QStringLiteral("path"), QStringLiteral("/public/v1/users")},
                                {QStringLiteral("query"),
                                 QStringLiteral("id=%1").arg(byIdTarget)}});
        root.insert(QStringLiteral("shape"), shape);
        root.insert(QStringLiteral("status"), byId.status);
        root.insert(QStringLiteral("body"), redactedBodyValue(byId.body));
        if (!writeFixture(dirPath, QStringLiteral("user-by-id.json"), root, &errorText)) {
            printDiagnostic(QStringLiteral("freeze-write: redaction=failed %1").arg(errorText));
            return 7;
        }
    }

    // (f) the follow-state record: the 04-04 /followers/{id} negative, then the
    // PROVEN channel-users document (04-16). Source and field come only from a
    // 200 that actually carries following_since.
    const QString candidatePath =
        QStringLiteral("/api/v2/channels/%1/followers/%2").arg(slug).arg(byIdTarget);
    const auto follow = capture([&write, &slug, byIdTarget](
                                    whisper::kick::KickWrite::CaptureCallback done) {
        write.captureFollowCandidate(slug, byIdTarget, std::move(done));
    });
    printDiagnostic(QStringLiteral("freeze-write: f=follow-candidate status=%1")
                        .arg(follow.status));

    const QString followUsername = username.isEmpty() ? firstUserName(self.body) : username;
    const QString channelUserPath =
        QStringLiteral("/api/v2/channels/%1/users/%2").arg(slug, followUsername);
    whisper::kick::KickWrite::CaptureResponse channelUser;
    if (!followUsername.isEmpty()) {
        channelUser = capture([&write, &slug, &followUsername](
                                  whisper::kick::KickWrite::CaptureCallback done) {
            write.captureChannelUser(slug, followUsername, std::move(done));
        });
        printDiagnostic(QStringLiteral("freeze-write: g=channel-user user=%1 status=%2")
                            .arg(followUsername)
                            .arg(channelUser.status));
        {
            QJsonObject root;
            root.insert(QStringLiteral("request"),
                        QJsonObject{{QStringLiteral("method"), QStringLiteral("GET")},
                                    {QStringLiteral("path"), channelUserPath}});
            root.insert(QStringLiteral("status"), channelUser.status);
            root.insert(QStringLiteral("body"), redactedBodyValue(channelUser.body));
            if (!writeFixture(dirPath, QStringLiteral("channel-user.json"), root,
                              &errorText)) {
                printDiagnostic(QStringLiteral("freeze-write: redaction=failed %1")
                                    .arg(errorText));
                return 7;
            }
        }
    } else {
        printDiagnostic(QStringLiteral("freeze-write: g=channel-user user=<missing>"));
    }

    QString source = QStringLiteral("none");
    QString sinceField;
    if (!meFollowField.isEmpty()) {
        source = QStringLiteral("me");
        sinceField = meFollowField;
    } else if (channelUser.status == 200
               && hasTopLevelField(channelUser.body,
                                   whisper::kick::KickWrite::followSinceField())) {
        source = channelUserPath;
        sinceField = whisper::kick::KickWrite::followSinceField();
    }
    {
        QJsonObject root;
        root.insert(QStringLiteral("attempts"),
                    QJsonArray{QJsonObject{{QStringLiteral("path"), candidatePath},
                                           {QStringLiteral("status"), follow.status}},
                               QJsonObject{{QStringLiteral("path"), channelUserPath},
                                           {QStringLiteral("status"), channelUser.status}}});
        root.insert(QStringLiteral("source"), source);
        root.insert(QStringLiteral("sinceField"), sinceField);
        if (!writeFixture(dirPath, QStringLiteral("follow-state.json"), root, &errorText)) {
            printDiagnostic(QStringLiteral("freeze-write: redaction=failed %1").arg(errorText));
            return 7;
        }
    }

    write.close();
    printDiagnostic(QStringLiteral("freeze-write: fixtures=%1 follow-source=%2")
                        .arg(dirPath, source));
    if (!coreLanded) {
        printDiagnostic(QStringLiteral("freeze-write: result=incomplete — a core capture failed"));
        return 5;
    }
    printDiagnostic(QStringLiteral("freeze-write: result=ok"));
    return 0;
}

// ── 04-06: the moderation probe ──────────────────────────────────────────
// Sends ONE ban request with the SHIPPING body to a caller-named target and
// prints the raw status + body excerpt. Non-destructive when the target id
// does not exist: its job is to separate "the token/route is refused" from
// "the client never sent anything" when a moderation button looks dead.
int runLiveBanProbe(qint64 broadcasterUserId, qint64 targetUserId, int minutes)
{
    attachToParentConsole();
    if (broadcasterUserId <= 0 || targetUserId <= 0) {
        printDiagnostic(QStringLiteral("live-ban-probe: ids=<missing>"));
        return 4;
    }

    auto *auth = whisper::auth::AuthController::instance();
    auth->restore();
    if (!auth->signedIn() || auth->accessToken().isEmpty()) {
        printDiagnostic(QStringLiteral(
            "live-ban-probe: signed-in=no — sign in to the app first, then retry"));
        return 6;
    }

    whisper::kick::KickWrite write;
    write.setTokenProvider([auth] { return auth->accessToken(); });

    QEventLoop loop;
    whisper::kick::KickWrite::CaptureResponse response;
    write.captureBan(broadcasterUserId, targetUserId, minutes,
                     QStringLiteral("whisper moderation probe"),
                     [&response, &loop](whisper::kick::KickWrite::CaptureResponse result) {
        response = std::move(result);
        loop.quit();
    });
    QTimer timeout;
    timeout.setSingleShot(true);
    timeout.setInterval(20'000);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    timeout.start();
    loop.exec();

    const QString body = QString::fromUtf8(response.body.left(300)).simplified();
    printDiagnostic(QStringLiteral("live-ban-probe: status=%1 network=%2 body=%3")
                        .arg(response.status)
                        .arg(response.networkError.isEmpty() ? QStringLiteral("none")
                                                             : response.networkError,
                             body));
    write.close();
    if (response.status == 200 || response.status == 204) {
        printDiagnostic(QStringLiteral("live-ban-probe: result=accepted"));
        return 0;
    }
    printDiagnostic(QStringLiteral("live-ban-probe: result=refused"));
    return 3;
}

// ── 04-06: the source-level moderation probe ─────────────────────────────
// Exercises the SHIPPING seam (KickChatSource::banUser) end to end: connect,
// then one ban request to a caller-named target, reporting the emission and
// how long it took. An immediate failure is the client-side gate; a failure
// after a round trip is the server's verdict. Non-destructive for a
// nonexistent target id.
int runLiveBanSourceProbe(const QString &slug, qint64 targetUserId, int minutes)
{
    attachToParentConsole();
    if (slug.isEmpty() || targetUserId <= 0) {
        printDiagnostic(QStringLiteral("live-ban-source: args=<missing>"));
        return 4;
    }

    auto *auth = whisper::auth::AuthController::instance();
    auth->restore();
    if (!auth->signedIn() || auth->accessToken().isEmpty()) {
        printDiagnostic(QStringLiteral(
            "live-ban-source: signed-in=no — sign in to the app first, then retry"));
        return 6;
    }

    whisper::kick::KickChatSource source;
    source.setTokenProvider([auth] { return auth->accessToken(); });
    source.setRefreshHandler([auth](std::function<void(bool)> done) {
        auth->refreshIfNeeded(std::move(done));
    });
    source.setSelfIdentity(auth->displayName(), auth->userId());

    bool requested = false;
    bool succeeded = false;
    bool failed = false;
    QString failReason;
    QString lookupReason;
    QElapsedTimer clock;
    QEventLoop loop;

    QObject::connect(&source, &whisper::ChatSource::stateChanged, &source,
                     [&](whisper::ChatSource::State state) {
        if (state != whisper::ChatSource::State::Connected || requested) {
            return;
        }
        requested = true;
        // One turn later, so the lookup that supplies the broadcaster id has
        // fully settled (the same 300 ms window --live-send uses).
        QTimer::singleShot(400, &source, [&] {
            clock.start();
            source.banUser(targetUserId, minutes, QStringLiteral("whisper probe"));
        });
    });
    QObject::connect(&source, &whisper::ChatSource::lookupFailed, &source,
                     [&](const QString &reason) {
        lookupReason = reason;
        loop.quit();
    });
    QObject::connect(&source, &whisper::ChatSource::moderationSucceeded, &source,
                     [&](const QString &verb) {
        printDiagnostic(QStringLiteral("live-ban-source: verb=%1").arg(verb));
        succeeded = true;
        loop.quit();
    });
    QObject::connect(&source, &whisper::ChatSource::moderationFailed, &source,
                     [&](const QString &reason) {
        failReason = reason;
        failed = true;
        loop.quit();
    });

    QTimer timeout;
    timeout.setSingleShot(true);
    timeout.setInterval(25'000);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    timeout.start();

    source.openSlug(slug);
    loop.exec();
    source.close();

    if (!lookupReason.isEmpty()) {
        printDiagnostic(QStringLiteral("live-ban-source: lookup=failed reason=%1")
                            .arg(lookupReason));
        return 3;
    }
    if (!succeeded && !failed) {
        printDiagnostic(QStringLiteral("live-ban-source: result=timeout"));
        return 5;
    }
    const qint64 elapsed = clock.isValid() ? clock.elapsed() : -1;
    printDiagnostic(QStringLiteral("live-ban-source: result=%1 reason=%2 elapsed-ms=%3")
                        .arg(succeeded ? QStringLiteral("succeeded")
                                       : QStringLiteral("failed"),
                             succeeded ? QStringLiteral("none") : failReason)
                        .arg(elapsed));
    // The probe asserts reachability, not permission: a server verdict that the
    // body is invalid for a nonexistent user is a REACHED endpoint.
    return elapsed > 0 ? 0 : 7;
}

// ── 04-02/04-10: the live send proof ─────────────────────────────────────
// Opens a real channel through the production source, sends ONE probe on the
// source's own send seam, and reports submission separately from settlement.
// A live echo and a history-verification success both settle the optimistic
// row, but only sendEchoConfirmed proves that an echo frame carried the uuid.
int runLiveSend(const QString &slug)
{
    attachToParentConsole();
    if (slug.isEmpty()) {
        printDiagnostic(QStringLiteral("live-send: slug=<missing>"));
        return 4;
    }

    auto *auth = whisper::auth::AuthController::instance();
    auth->restore();
    if (!auth->signedIn() || auth->accessToken().isEmpty()) {
        printDiagnostic(QStringLiteral(
            "live-send: signed-in=no — sign in to the app first, then retry"));
        return 6;
    }

    whisper::kick::KickChatSource source;
    source.setTokenProvider([auth] { return auth->accessToken(); });
    source.setRefreshHandler([auth](std::function<void(bool)> done) {
        auth->refreshIfNeeded(std::move(done));
    });
    // 04-05: author the optimistic row under the signed-in identity.
    source.setSelfIdentity(auth->displayName(), auth->userId());

    bool connected = false;
    bool lookupFailed = false;
    bool submitted = false;
    bool echoConfirmed = false;
    bool succeeded = false;
    bool failed = false;
    QString failReason;
    QString lookupReason;
    // 04-05: the optimistic row's index at send time — the dimmed row the
    // owner asked for. Success proves that SAME row flipped in place.
    int pendingRow = -1;
    QEventLoop loop;

    QObject::connect(&source, &whisper::ChatSource::stateChanged, &source,
                     [&connected, &source, &pendingRow](whisper::ChatSource::State state) {
        if (state == whisper::ChatSource::State::Connected && !connected) {
            connected = true;
            // One turn later: the lookup that produced the broadcaster id
            // has fully settled, so a type:"user" body can be built.
            QTimer::singleShot(300, &source, [&source, &pendingRow] {
                source.sendMessage(QStringLiteral("whisper protocol probe"));
                // The optimistic row inserted SYNCHRONOUSLY inside
                // sendMessage — assert it here, before any echo.
                auto *model = source.model();
                const int last = model->rowCount() - 1;
                pendingRow = (last >= 0 && model->isPendingAt(last)) ? last : -1;
                printDiagnostic(pendingRow >= 0
                                    ? QStringLiteral("live-send: pending-insert=yes")
                                    : QStringLiteral("live-send: pending-insert=no"));
            });
        }
    });
    QObject::connect(&source, &whisper::ChatSource::lookupFailed, &source,
                     [&lookupFailed, &lookupReason, &loop](const QString &reason) {
        lookupFailed = true;
        lookupReason = reason;
        loop.quit();
    });
    QObject::connect(&source,
                     static_cast<void (whisper::ChatSource::*)(QString)>(
                         &whisper::ChatSource::sendStarted),
                     &source, [&submitted](const QString &) { submitted = true; });
    QObject::connect(&source,
                     static_cast<void (whisper::ChatSource::*)(QString)>(
                         &whisper::ChatSource::sendEchoConfirmed),
                     &source, [&echoConfirmed](const QString &) { echoConfirmed = true; });
    QObject::connect(&source,
                     static_cast<void (whisper::ChatSource::*)(QString)>(
                         &whisper::ChatSource::sendSucceeded),
                     &source, [&succeeded, &loop](const QString &) {
        succeeded = true;
        loop.quit();
    });
    QObject::connect(&source,
                     static_cast<void (whisper::ChatSource::*)(QString, QString, QString)>(
                         &whisper::ChatSource::sendFailed),
                     &source, [&failed, &failReason, &loop](
                         const QString &, const QString &reason, const QString &) {
        failed = true;
        failReason = reason;
        loop.quit();
    });

    QTimer timeout;
    timeout.setSingleShot(true);
    timeout.setInterval(30'000);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);

    timeout.start();
    source.openSlug(slug);
    loop.exec();
    timeout.stop();

    QString line;
    int exitCode = 1;
    if (lookupFailed) {
        exitCode = 3;
        line = QStringLiteral("live-send: connected=no result=lookup-failed reason=%1")
                   .arg(lookupReason);
    } else if (succeeded) {
        // Submission is already known from the synchronous start signal. The
        // settlement authority is independent: echo-resolved only when the
        // echo-confirmed edge fired, otherwise history verification settled it.
        exitCode = 0;
        auto *model = source.model();
        const bool resolvedInPlace = pendingRow >= 0 && pendingRow < model->rowCount()
                                     && !model->isPendingAt(pendingRow);
        const QString wireId = resolvedInPlace
            ? model->data(model->index(pendingRow, 0),
                          whisper::ChatMessageModel::MessageIdRole).toString()
            : QString();
        printDiagnostic(QStringLiteral("live-send: confirm=row-updated rows=%1 wire-id=%2")
                            .arg(resolvedInPlace ? 1 : 0)
                            .arg(!wireId.isEmpty() ? QStringLiteral("yes")
                                                   : QStringLiteral("no")));
        // Do not infer HTTP/echo order from submission: both orderings emit
        // the same synchronous start, while echo authority has its own signal.
        line = QStringLiteral(
                   "live-send: connected=yes submitted=%1 settlement=%2")
                   .arg(submitted ? QStringLiteral("yes") : QStringLiteral("no"),
                        echoConfirmed ? QStringLiteral("echo")
                                      : QStringLiteral("verification"));
    } else if (failed) {
        exitCode = 5;
        line = QStringLiteral("live-send: connected=%1 submitted=%2 result=failed reason=%3")
                   .arg(connected ? QStringLiteral("yes") : QStringLiteral("no"),
                        submitted ? QStringLiteral("yes") : QStringLiteral("no"), failReason);
    } else {
        line = QStringLiteral("live-send: connected=%1 submitted=%2 result=timeout")
                   .arg(connected ? QStringLiteral("yes") : QStringLiteral("no"),
                        submitted ? QStringLiteral("yes") : QStringLiteral("no"));
    }
    printDiagnostic(line);
    source.stop(); // the Pitfall-6 discipline — stop on every exit path
    return exitCode;
}

// 04-05 (G-04-5): the multi-send burst probe. It exists because the defect the
// author reported — a send that vanished from chat and reappeared in the input —
// only shows up when several POSTs go out while the room socket is still
// subscribing, so their echo frames have no listener. Each body is measured in
// the MODEL after everything settles, which is the user-visible truth:
// settled=yes pending-left=0 rows=1,1,1,1,1 means no row was left dimmed and
// every body is present exactly once. A body counted 0 is the reported defect.
int runLiveSendBurst(const QString &slug, int count)
{
    attachToParentConsole();
    if (slug.isEmpty()) {
        printDiagnostic(QStringLiteral("live-burst: slug=<missing>"));
        return 4;
    }
    if (count < 2 || count > 8) {
        printDiagnostic(QStringLiteral("live-burst: count=%1 (expected 2..8)").arg(count));
        return 4;
    }

    auto *auth = whisper::auth::AuthController::instance();
    auth->restore();
    if (!auth->signedIn() || auth->accessToken().isEmpty()) {
        printDiagnostic(QStringLiteral(
            "live-burst: signed-in=no — sign in to the app first, then retry"));
        return 6;
    }

    whisper::kick::KickChatSource source;
    source.setTokenProvider([auth] { return auth->accessToken(); });
    source.setRefreshHandler([auth](std::function<void(bool)> done) {
        auth->refreshIfNeeded(std::move(done));
    });
    source.setSelfIdentity(auth->displayName(), auth->userId());

    QStringList bodies;
    // A per-run token: earlier probe runs posted the same texts, so their rows
    // come back in this session's history backfill. Unique bodies keep the
    // count meaningful — a body counted twice is then a duplicate THIS run
    // created, never residue from a previous one.
    const QString token = QDateTime::currentDateTime().toString(QStringLiteral("hhmmss"));
    for (int i = 1; i <= count; ++i) {
        bodies.append(QStringLiteral("whisper burst %1.%2").arg(token).arg(i));
    }
    printDiagnostic(QStringLiteral("live-burst: token=%1 count=%2").arg(token).arg(count));

    bool connected = false;
    bool issued = false;
    bool lookupFailed = false;
    QString lookupReason;
    int inserted = 0;
    int late = 0;
    int submitted = 0;
    int echoes = 0;
    qint64 issuedAtMs = 0;
    QStringList unconfirmed;
    QEventLoop loop;

    // The measurement is the same one the author makes with their eyes: how
    // many rows still look dimmed, and how many times each body appears as a
    // settled row.
    const auto measure = [&source, &bodies](QStringList *details) {
        auto *model = source.model();
        int pendingLeft = 0;
        QVector<int> perBody(bodies.size(), 0);
        for (int row = 0; row < model->rowCount(); ++row) {
            const QModelIndex index = model->index(row, 0);
            if (model->data(index, whisper::ChatMessageModel::PendingRole).toBool()) {
                ++pendingLeft;
                continue;
            }
            const QString text =
                model->data(index, whisper::ChatMessageModel::DisplayTextRole).toString();
            const int bodyIndex = bodies.indexOf(text);
            if (bodyIndex >= 0) {
                ++perBody[bodyIndex];
                if (details != nullptr) {
                    details->append(
                        QStringLiteral("row b%1 id=%2 wire=%3 at=%4")
                            .arg(QString::number(bodyIndex + 1),
                                 model->data(index, whisper::ChatMessageModel::MessageIdRole)
                                     .toString(),
                                 model->data(index, whisper::ChatMessageModel::MessageIdRole)
                                             .toString()
                                             .isEmpty()
                                     ? QStringLiteral("none")
                                     : QStringLiteral("yes"),
                                 model->data(index, whisper::ChatMessageModel::TimeTextRole)
                                     .toString()));
                }
            }
        }
        return std::make_pair(pendingLeft, perBody);
    };

    QObject::connect(&source, &whisper::ChatSource::stateChanged, &source,
                     [&connected, &source, &issued, &inserted, &bodies, &issuedAtMs](whisper::ChatSource::State state) {
        if (state != whisper::ChatSource::State::Connected || connected) {
            return;
        }
        connected = true;
        // The same 300 ms turn --live-send waits for the broadcaster id, then
        // every body goes out in one tick so the POSTs race the subscription
        // exactly as a fast typist's do.
        QTimer::singleShot(300, &source, [&source, &issued, &inserted, &bodies, &issuedAtMs] {
            issuedAtMs = QDateTime::currentMSecsSinceEpoch();
            for (const QString &body : bodies) {
                source.sendMessage(body);
            }
            issued = true;
            auto *model = source.model();
            int dimmed = 0;
            for (int row = 0; row < model->rowCount(); ++row) {
                if (model->data(model->index(row, 0),
                                whisper::ChatMessageModel::PendingRole).toBool()) {
                    ++dimmed;
                }
            }
            inserted = dimmed;
        });
    });
    QObject::connect(&source, &whisper::ChatSource::lookupFailed, &source,
                     [&lookupFailed, &lookupReason, &loop](const QString &reason) {
        lookupFailed = true;
        lookupReason = reason;
        loop.quit();
    });
    QObject::connect(&source,
                     static_cast<void (whisper::ChatSource::*)(QString, QString, QString)>(
                         &whisper::ChatSource::sendFailed),
                     &source, [&unconfirmed](const QString &, const QString &reason,
                                            const QString &body) {
        Q_UNUSED(reason);
        unconfirmed.append(body);
    });
    QObject::connect(&source, &whisper::ChatSource::sendConfirmedLate, &source,
                     [&late](const QString &body) {
        Q_UNUSED(body);
        ++late;
    });
    QObject::connect(&source,
                     static_cast<void (whisper::ChatSource::*)(QString)>(
                         &whisper::ChatSource::sendStarted),
                     &source, [&submitted](const QString &) { ++submitted; });
    QObject::connect(&source,
                     static_cast<void (whisper::ChatSource::*)(QString)>(
                         &whisper::ChatSource::sendEchoConfirmed),
                     &source, [&echoes](const QString &) { ++echoes; });
    // The settle edge: the in-flight count reaching zero is the ONLY signal
    // every send has finished, whether by echo, by verification, or by an
    // honest unconfirmed. Echoes are counted only by sendEchoConfirmed above;
    // verified = submitted - echoes - unconfirmed, printed below.
    QObject::connect(&source, &whisper::ChatSource::sendPendingChanged, &source,
                     [&source, &issued, &loop] {
        if (issued && !source.sendPending()) {
            loop.quit();
        }
    });

    QTimer timeout;
    timeout.setSingleShot(true);
    // 60 s: the echo window is 15 s of CONNECTED time and the verification
    // page lands after that, so a 30 s cap would kill the very branch under test.
    timeout.setInterval(60'000);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);

    timeout.start();
    source.openSlug(slug);
    loop.exec();
    timeout.stop();

    int exitCode = 0;
    QString line;
    if (lookupFailed) {
        exitCode = 3;
        line = QStringLiteral("live-burst: connected=no result=lookup-failed reason=%1")
                   .arg(lookupReason);
    } else if (!connected || !issued) {
        exitCode = 1;
        line = QStringLiteral("live-burst: connected=%1 issued=%2 result=timeout")
                   .arg(connected ? QStringLiteral("yes") : QStringLiteral("no"),
                        issued ? QStringLiteral("yes") : QStringLiteral("no"));
    } else {
        QStringList details;
        const auto [pendingLeft, perBody] = measure(&details);
        QStringList counts;
        bool allOnce = true;
        for (int i = 0; i < perBody.size(); ++i) {
            counts.append(QString::number(perBody.at(i)));
            if (perBody.at(i) != 1) {
                allOnce = false;
            }
        }
        const bool settled = !source.sendPending();
        if (!settled || pendingLeft != 0 || !allOnce) {
            exitCode = 5;
        }
        const qint64 elapsed = issuedAtMs > 0
            ? QDateTime::currentMSecsSinceEpoch() - issuedAtMs
            : 0;
        const QString head = QStringLiteral(
                                 "live-burst: sent=%1 inserted=%2 settled=%3 pending-left=%4 rows=%5")
                                 .arg(QString::number(submitted),
                                      QString::number(inserted),
                                      settled ? QStringLiteral("yes")
                                              : QStringLiteral("no"),
                                      QString::number(pendingLeft),
                                      counts.join(QLatin1Char(',')));
        const QString tail = QStringLiteral(
                                 " unconfirmed=%1 late=%2 echoes=%3 verified=%4 elapsed-ms=%5 result=%6")
                                 .arg(unconfirmed.isEmpty() ? QStringLiteral("0")
                                                            : unconfirmed.join(QLatin1Char('|')),
                                      QString::number(late), QString::number(echoes),
                                      QString::number(qMax(0, submitted - echoes
                                                              - unconfirmed.size())),
                                      QString::number(elapsed),
                                      exitCode == 0 ? QStringLiteral("all-in-chat")
                                                    : QStringLiteral("vanished-or-dimmed"));
        line = head + tail;
        if (exitCode != 0) {
            // Which copy is which: a history row carries a server minute, an
            // optimistic row the constructor clock, a wire id only on the
            // copies that came from the server.
            printDiagnostic(QStringLiteral("live-burst: detail=%1")
                                .arg(details.join(QStringLiteral(" | "))));
        }
    }
    printDiagnostic(line);
    source.stop();
    return exitCode;
}

} // namespace

int main(int argc, char *argv[])
{
    StartupProfile profile;
    QVector<QByteArray> qtArgStorage;
    QString profileError;
    if (!selectStartupProfile(argc, argv, &profile, &qtArgStorage, &profileError)) {
        attachToParentConsole();
        printDiagnostic(QStringLiteral("profile: invalid: ") + singleLine(profileError));
        return 2;
    }

    // This diagnostic is intentionally pre-QGuiApplication: it proves profile
    // selection without constructing a window, controller, or QSettings.
    if (hasRawFlag(argc, argv, QStringLiteral("--print-profile"))) {
        attachToParentConsole();
        printDiagnostic(QStringLiteral(
                            "profile: organization=%1 application=%2 version=%3 "
                            "catalog-user-agent=%4")
                            .arg(profile.organizationName, profile.applicationName,
                                 QStringLiteral(WHISPER_VERSION_STRING),
                                 QString::fromLatin1(whisper::EmoteCatalog::userAgent())));
        return 0;
    }

    QVector<char *> qtArgv;
    qtArgv.reserve(qtArgStorage.size() + 1);
    for (QByteArray &arg : qtArgStorage) {
        qtArgv.append(arg.data());
    }
    qtArgv.append(nullptr);
    int qtArgc = static_cast<int>(qtArgv.size() - 1);
    QGuiApplication app(qtArgc, qtArgv.data());

    // Apply the selected identity before ThemeController, AuthController, or
    // any other QSettings consumer is constructed. No-flag launches keep the
    // longstanding Whisper/Whisper registry location and all existing keys.
    QCoreApplication::setOrganizationName(profile.organizationName);
    QCoreApplication::setApplicationName(profile.applicationName);
    QCoreApplication::setApplicationVersion(QStringLiteral(WHISPER_VERSION_STRING));
    QGuiApplication::setWindowIcon(QIcon(QStringLiteral(":/whisper.png")));

    whisper::ApplicationOptions options;
    const QStringList args = app.arguments();
    // --record pairs with --live-smoke wherever it appears on the line.
    const bool record = args.contains(QStringLiteral("--record"));
    for (int i = 1; i < args.size(); ++i) {
        if (args.at(i) == QStringLiteral("--replay")) {
            // 02-08: offline replay of a captured corpus through the real
            // dispatch. No path (or a following flag) means the default
            // %APPDATA%/raw-frames/frames.jsonl corpus.
            QString path;
            if (i + 1 < args.size() && !args.at(i + 1).startsWith(QLatin1String("--"))) {
                path = args.at(++i);
            }
            if (path.isEmpty()) {
                path = whisper::kick::RawFrameLog::defaultDirectory()
                     + QStringLiteral("/frames.jsonl");
            }
            return runFrameReplay(path);
        } else if (args.at(i) == QStringLiteral("--capture-events")) {
            // 02-08: one bounded live window. Optional seconds token is
            // consumed ONLY when it parses as a positive integer; clamped
            // to 10..1800 with a 300 s default.
            QString slug;
            if (i + 1 < args.size() && !args.at(i + 1).startsWith(QLatin1String("--"))) {
                slug = args.at(++i);
            }
            int seconds = 300;
            if (i + 1 < args.size()) {
                bool ok = false;
                const int parsed = args.at(i + 1).toInt(&ok);
                if (ok && parsed > 0) {
                    seconds = qBound(10, parsed, 1800);
                    ++i;
                }
            }
            return runCaptureEvents(slug, seconds);
        } else if (args.at(i) == QStringLiteral("--probe")) {
            // The D-10 spike harness: one live lookup, one line, exit
            // 0/3/4 — returns before any QML engine is created.
            const QString slug = (i + 1 < args.size()) ? args.at(i + 1) : QString();
            return runChannelProbe(slug);
        } else if (args.at(i) == QStringLiteral("--live-smoke")) {
            // The live end-to-end gate: the REAL source headless, the
            // raw-frame corpus force-enabled, one diagnostic line,
            // exit 0/1/3/4 (see runLiveSmoke).
            const QString slug = (i + 1 < args.size()) ? args.at(i + 1) : QString();
            return runLiveSmoke(slug, record);
        } else if (args.at(i) == QStringLiteral("--freeze-write")) {
            // 04-02: the authenticated protocol freeze — five captures plus
            // the follow-state record, written redacted; returns before any
            // QML engine like --live-smoke. 04-16: an optional username names
            // the channel-users follow capture (default: the signed-in user).
            const QString slug = (i + 1 < args.size()) ? args.at(i + 1) : QString();
            const QString username =
                (i + 2 < args.size() && !args.at(i + 2).startsWith(QStringLiteral("--")))
                    ? args.at(i + 2)
                    : QString();
            return runFreezeWrite(slug, username);
        } else if (args.at(i) == QStringLiteral("--live-send")) {
            // 04-10: one real send through the production seam, reporting
            // submission separately from echo or verification settlement.
            const QString slug = (i + 1 < args.size()) ? args.at(i + 1) : QString();
            return runLiveSend(slug);
        } else if (args.at(i) == QStringLiteral("--live-send-burst")) {
            // 04-05 (G-04-5): several sends in one tick, measured in the model
            // after everything settles — proves a send whose echo was missed is
            // verified into chat instead of vanishing.
            const QString slug = (i + 1 < args.size()) ? args.at(i + 1) : QString();
            int count = 5;
            if (i + 2 < args.size()) {
                bool ok = false;
                const int parsed = args.at(i + 2).toInt(&ok);
                if (ok) {
                    count = parsed;
                }
            }
            return runLiveSendBurst(slug, count);
        } else if (args.at(i) == QStringLiteral("--live-ban-probe")) {
            // 04-06: one real ban request with the shipping body, raw status
            // out. Non-destructive when the target id does not exist — it tells
            // a permission verdict apart from a client-side dead end.
            qint64 broadcaster = 0;
            qint64 target = 0;
            int minutes = 1;
            if (i + 1 < args.size()) {
                broadcaster = args.at(i + 1).toLongLong();
            }
            if (i + 2 < args.size()) {
                target = args.at(i + 2).toLongLong();
            }
            if (i + 3 < args.size()) {
                bool ok = false;
                const int parsed = args.at(i + 3).toInt(&ok);
                if (ok) {
                    minutes = parsed;
                }
            }
            return runLiveBanProbe(broadcaster, target, minutes);
        } else if (args.at(i) == QStringLiteral("--live-ban-source")) {
            // 04-06: the SHIPPING seam end to end — connect, then one ban
            // request to a caller-named target. Non-destructive for an id that
            // does not exist.
            const QString slug = (i + 1 < args.size()) ? args.at(i + 1) : QString();
            qint64 target = 0;
            int minutes = 1;
            if (i + 2 < args.size()) {
                target = args.at(i + 2).toLongLong();
            }
            if (i + 3 < args.size()) {
                bool ok = false;
                const int parsed = args.at(i + 3).toInt(&ok);
                if (ok) {
                    minutes = parsed;
                }
            }
            return runLiveBanSourceProbe(slug, target, minutes);
        } else if (args.at(i) == QStringLiteral("--stress-close")) {
            // The Pitfall-6 close ritual: N open→connect→close cycles,
            // mid-negotiation aborts included; exit 0 = all cycles landed.
            const QString slug = (i + 1 < args.size()) ? args.at(i + 1) : QString();
            int cycles = 10;
            if (i + 2 < args.size()) {
                bool ok = false;
                const int parsed = args.at(i + 2).toInt(&ok);
                if (ok && parsed > 0 && parsed <= 1000) {
                    cycles = parsed;
                }
            }
            return runStressClose(slug, cycles);
        } else if (args.at(i) == QStringLiteral("--lifecycle-smoke")) {
            // The CONN-02 live lifecycle gate: the real session held
            // across an INJECTED-short refresh boundary (~20 s) and
            // proven alive 2 × ttl later; exit 0/1/3/4.
            const QString slug = (i + 1 < args.size()) ? args.at(i + 1) : QString();
            return runLifecycleSmoke(slug);
        } else if (args.at(i) == QStringLiteral("--soak")) {
            // 05-11 (D5-32): exactly three normalized distinct roles plus an
            // integral duration. Validation happens before Application or any
            // QSettings/source object is constructed.
            if (!options.soakSlugs.isEmpty()) {
                printDiagnostic(QStringLiteral("soak: --soak may be specified only once"));
                return 2;
            }
            if (i + 4 >= args.size()) {
                printDiagnostic(QStringLiteral(
                    "soak: --soak requires <live> <quiet> <offline-or-unknown> <minutes>"));
                return 2;
            }
            QStringList roles;
            for (int role = 0; role < 3; ++role) {
                const QString raw = args.at(++i);
                if (raw.startsWith(QLatin1String("--"))) {
                    printDiagnostic(QStringLiteral("soak: missing role %1").arg(role + 1));
                    return 2;
                }
                const QString slug = raw.trimmed().toLower();
                if (!isDiagnosticSlug(slug)) {
                    printDiagnostic(QStringLiteral("soak: invalid role slug '")
                                    + singleLine(raw) + QStringLiteral("'"));
                    return 2;
                }
                if (roles.contains(slug)) {
                    printDiagnostic(QStringLiteral("soak: duplicate role slug '")
                                    + slug + QStringLiteral("'"));
                    return 2;
                }
                roles.append(slug);
            }
            const QString minutesText = args.at(++i).trimmed();
            bool minutesOk = false;
            const int minutes = minutesText.toInt(&minutesOk);
            constexpr int kMaximumSoakMinutes = std::numeric_limits<int>::max() / 60'000;
            if (!minutesOk || minutes < 120 || minutes > kMaximumSoakMinutes) {
                printDiagnostic(QStringLiteral(
                    "soak: minutes must be an integer from 120 through %1")
                                    .arg(kMaximumSoakMinutes));
                return 2;
            }
            if (i + 1 < args.size() && !args.at(i + 1).startsWith(QLatin1Char('-'))) {
                printDiagnostic(QStringLiteral("soak: unexpected argument after --soak: ")
                                + singleLine(args.at(i + 1)));
                return 2;
            }
            options.soakSlugs = roles;
            options.soakMinutes = minutes;
        } else if (args.at(i) == QStringLiteral("--soak-startup-check")) {
            if (options.soakStartupCheck) {
                printDiagnostic(QStringLiteral(
                    "soak: --soak-startup-check may be specified only once"));
                return 2;
            }
            options.soakStartupCheck = true;
        } else if (args.at(i) == QStringLiteral("--smoke")) {
            options.smoke = true;
            // The offline gate stays mock-driven forever (it must pass
            // with no network, including from deployed artifacts).
            options.useMock = true;
        } else if (args.at(i) == QStringLiteral("--mock-scenario") && i + 1 < args.size()) {
            options.mockScenario = args.at(++i);
            options.useMock = true;
        } else if (args.at(i) == QStringLiteral("--tab-restore-smoke-write")) {
            // 05-21 (POLH-02): the WRITE half of the offline process-restart
            // diagnostic — open these tabs, reorder/reselect, quit normally.
            if (options.tabRestoreWrite) {
                printDiagnostic(QStringLiteral(
                    "tab-restore: --tab-restore-smoke-write may be specified only once"));
                return 2;
            }
            const QString value =
                (i + 1 < args.size()
                 && !args.at(i + 1).startsWith(QLatin1String("--")))
                ? args.at(++i)
                : QString();
            if (value.isEmpty()) {
                printDiagnostic(QStringLiteral(
                    "tab-restore: --tab-restore-smoke-write requires a comma-separated slug list"));
                return 2;
            }
            for (const QString &piece : value.split(QLatin1Char(','))) {
                const QString slug = piece.trimmed();
                if (!isDiagnosticSlug(slug)) {
                    printDiagnostic(QStringLiteral("tab-restore: invalid write slug '")
                                    + singleLine(piece) + QStringLiteral("'"));
                    return 2;
                }
                options.tabRestoreSlugs.append(slug);
            }
            options.tabRestoreWrite = true;
        } else if (args.at(i) == QStringLiteral("--tab-restore-smoke-read")) {
            // 05-21: the READ half — a normal launch restore, then a transcript.
            if (options.tabRestoreRead) {
                printDiagnostic(QStringLiteral(
                    "tab-restore: --tab-restore-smoke-read may be specified only once"));
                return 2;
            }
            options.tabRestoreRead = true;
        } else if (args.at(i) == QStringLiteral("--proxy-runtime-smoke")) {
            // 05-22 (D5-24/D5-27): the REAL-launch proxy isolation probe. It
            // performs the normal profile-isolated restore against real
            // sources, then reports the applied global route and each row's
            // state. Read-only: it adds one transcript and a quit.
            if (options.proxyRuntimeSmoke) {
                printDiagnostic(QStringLiteral(
                    "proxy-runtime: --proxy-runtime-smoke may be specified only once"));
                return 2;
            }
            options.proxyRuntimeSmoke = true;
        } else if (args.at(i) == QStringLiteral("--tab-restore-fail-slug")) {
            // 05-21: the one valid slug "restore-partial-failure" fails.
            const QString value =
                (i + 1 < args.size()
                 && !args.at(i + 1).startsWith(QLatin1String("--")))
                ? args.at(++i)
                : QString();
            const QString slug = value.trimmed();
            if (!isDiagnosticSlug(slug)) {
                printDiagnostic(QStringLiteral("tab-restore: invalid failure slug '")
                                + singleLine(value) + QStringLiteral("'"));
                return 2;
            }
            options.mockFailureSlug = slug;
        }
    }

    // 05-21: reject malformed diagnostic combinations BEFORE anything launches.
    // The diagnostic is offline by construction, so a real-source launch is a
    // usage error, never a silent network run.
    if (options.tabRestoreWrite && options.tabRestoreRead) {
        printDiagnostic(QStringLiteral(
            "tab-restore: write and read modes are mutually exclusive"));
        return 2;
    }
    if ((options.tabRestoreWrite || options.tabRestoreRead) && !options.useMock) {
        printDiagnostic(QStringLiteral(
            "tab-restore: the offline diagnostic requires --mock-scenario"));
        return 2;
    }
    if ((options.tabRestoreWrite || options.tabRestoreRead)
        && (!profile.supplied || !profile.suffix.startsWith(QLatin1String("tab-restore-")))) {
        printDiagnostic(QStringLiteral(
            "tab-restore: an explicit isolated --profile tab-restore-... is required"));
        return 2;
    }
    // 05-22: the proxy probe is the opposite of the tab-restore diagnostic —
    // it must run the real source path (a mock launch would bypass the very
    // route it reports) and cannot be combined with the offline transcripts.
    if (options.proxyRuntimeSmoke && options.useMock) {
        printDiagnostic(QStringLiteral(
            "proxy-runtime: the real-launch probe cannot run under a mock scenario"));
        return 2;
    }
    if (options.proxyRuntimeSmoke && (options.tabRestoreWrite || options.tabRestoreRead)) {
        printDiagnostic(QStringLiteral(
            "proxy-runtime: mutually exclusive with the tab-restore diagnostic"));
        return 2;
    }
    if (options.soakStartupCheck && options.soakSlugs.isEmpty()) {
        printDiagnostic(QStringLiteral("soak: --soak-startup-check requires --soak"));
        return 2;
    }
    if (!options.soakSlugs.isEmpty()) {
        if (!profile.supplied || !profile.suffix.startsWith(QLatin1String("soak-"))) {
            printDiagnostic(QStringLiteral(
                "soak: an explicit isolated --profile soak-... is required"));
            return 2;
        }
        if (options.smoke || options.tabRestoreWrite || options.tabRestoreRead
            || options.proxyRuntimeSmoke) {
            printDiagnostic(QStringLiteral(
                "soak: mutually exclusive with smoke, tab-restore and proxy-runtime diagnostics"));
            return 2;
        }
        if (options.useMock != options.soakStartupCheck) {
            printDiagnostic(QStringLiteral(
                "soak: the measured run uses real sources; only --soak-startup-check uses a mock"));
            return 2;
        }
        if (options.soakStartupCheck && options.mockScenario != QStringLiteral("steady")) {
            printDiagnostic(QStringLiteral(
                "soak: --soak-startup-check requires --mock-scenario steady"));
            return 2;
        }
    }
    options.profileSupplied = profile.supplied;
    if (options.mockScenario == QStringLiteral("restore-partial-failure")
        && options.mockFailureSlug.isEmpty()) {
        printDiagnostic(QStringLiteral(
            "tab-restore: restore-partial-failure requires --tab-restore-fail-slug"));
        return 2;
    }

    whisper::Application application(options);
    // A QML load failure must not enter exec() — return the failure
    // directly (see Application::qmlLoadFailed).
    if (application.qmlLoadFailed()) {
        return 1;
    }
    if (application.diagnosticStartupFailed()) {
        return 4;
    }
    return app.exec();
}
