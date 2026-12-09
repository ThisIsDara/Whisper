#pragma once

#include <QQmlApplicationEngine>
#include <QMetaObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVector>

#include <memory>

#include "app/SoakRegistry.h"

namespace whisper {

class EmoteCatalog;
class EmoteImageProvider;
class EmotePickerModel;
class EmoteRepository;
class AppSettings;
class MentionChime;
class ProxyController;
class TabListModel;
class ThemeController;
class UpdateController;

namespace kick {
class KickRest;
} // namespace kick

struct ApplicationOptions
{
    bool smoke = false;
    // The real kick source is the default; --mock-scenario (and --smoke's
    // offline gate) constructs the mock instead — non-shipping dev tooling.
    bool useMock = false;
    QString mockScenario = QStringLiteral("steady");
    // 05-21 (POLH-02): the offline process-restart diagnostic. Write mode
    // opens the supplied ordered tabs, reorders and reselects through the
    // NORMAL registry paths and quits; read mode performs the normal launch
    // restore and reports it. Both are mock-only and profile-isolated.
    bool tabRestoreWrite = false;
    bool tabRestoreRead = false;
    QStringList tabRestoreSlugs;
    // 05-22 (D5-24 / D5-27): the REAL-launch proxy isolation probe. Unlike
    // tabRestoreRead (mock-only by 05-21 contract), this performs the normal
    // profile-isolated restore against real sources, then prints which global
    // route the composition root applied plus each restored row's state and
    // quits. It is the only way to observe startup proxy ordering from
    // outside the process; nothing about production behaviour changes.
    bool proxyRuntimeSmoke = false;
    // 05-11 (POLH-02 / D5-32): the real three-tab soak. `profileSupplied` is
    // captured from raw argv by main so isolation is never inferred from a
    // display string. Startup-check uses the same branch with a steady mock.
    bool profileSupplied = false;
    QStringList soakSlugs;
    int soakMinutes = 0;
    bool soakStartupCheck = false;
    // The one slug the "restore-partial-failure" mock scenario fails.
    QString mockFailureSlug;
};

// Owns the AppSettings store, ThemeController, the TabListModel (which owns
// one ChatSource per open tab through an injected factory — kick::KickChatSource
// by default, MockChatSource behind --mock-scenario), and the
// QQmlApplicationEngine. Init order: settings → controller → tab registry →
// engine. The aboutToQuit teardown is connected BEFORE the engine loads and
// runs in the Pitfall-6 order: QML engine first, then stop() on EVERY tab's
// source (the registry's stopAll — in-flight I/O aborted, sockets closed,
// stopping flags set), then the AppSettings and QSettings syncs.
class Application
{
public:
    explicit Application(const ApplicationOptions &options);
    ~Application();

    Application(const Application &) = delete;
    Application &operator=(const Application &) = delete;

    // True when the QML module failed to load — main() must then return 1
    // WITHOUT entering exec() (a QCoreApplication::exit() call made before
    // exec() is reset by the loop, so the app would otherwise hang forever
    // in a windowless event loop instead of failing fast).
    bool qmlLoadFailed() const { return qmlLoadFailed_; }

    // A soak startup refusal is a diagnostic failure, not a normal launch.
    // main() returns non-zero without entering exec() when this is true.
    bool diagnosticStartupFailed() const { return diagnosticStartupFailed_; }

private:
    struct SoakTabObservation;
    void init();
    void teardown();
    // The only Application caller of AppSettings::saveTabs. A false verdict is
    // reported with fixed non-secret context; the live tab model is unchanged.
    bool persistCurrentTabs(const char *context);
    void scheduleSmokeQuit();
    // 05-21: the offline tab-restore diagnostic. Both helpers run only when
    // the matching ApplicationOptions flag is set and print ONE deterministic
    // transcript before quitting through the normal path.
    void runTabRestoreWriteDiagnostic();
    void scheduleTabRestoreTranscript();
    void printTabRestoreTranscript() const;
    // 05-22: the real-launch proxy diagnostic. Prints the applied global route
    // and one state line per restored row, then quits through the normal path.
    void scheduleProxyRuntimeTranscript();
    void printProxyRuntimeTranscript() const;
    // 05-11 (POLH-02 / D5-32): isolated restore-off three-tab soak lifecycle.
    bool startSoakSession();
    SoakRegistrySnapshot soakRegistrySnapshot() const;
    bool validateSoakRegistry(QString *reason) const;
    void reconcileSoakSources();
    void connectSoakSource(SoakTabObservation &observation);
    void printSoakStart();
    void printSoakSample();
    void printSoakFinal();
    void failSoakStartup(const QString &reason);
    void failSoakRegistry(const QString &reason);
    // 05-22 (POLH-02 / D5-25): flush every proxy-routed pool through the one
    // app-tier invalidator, printing one non-secret `proxy-cache: <owner>`
    // evidence line per cleared owner. Called by ProxyController's clearCaches
    // callback and only there.
    void clearProxyCaches();

    ApplicationOptions options_;
    // 05-03 (POLH-02): the one typed settings façade. Declared before every
    // consumer so it outlives them all — the engine is reset first, sources
    // stop second, and this object is still alive for the teardown sync.
    std::unique_ptr<AppSettings> appSettings_;
    // 261209-bs8: the one in-app updater. Declared before engine_ so the
    // updateController context property outlives every QML binding that reads
    // it (engine teardown resets the scene first).
    std::unique_ptr<UpdateController> updateController_;
    // 05-22 (POLH-02, D5-24/D5-26): the one global SOCKS5 route. The probe
    // service is the isolated KickRest adapter behind ProxyController's probe
    // callback; the controller owns validation, the single application-proxy
    // call site, and the clear/reconnect ordering. Declared probe-first so the
    // controller (which holds the callback that dereferences it) is destroyed
    // first, and both before the settings store they read.
    std::unique_ptr<kick::KickRest> proxyProbe_;
    std::unique_ptr<ProxyController> proxyController_;
    // 05-20 (MENT-01): the ONE production mention audio service. Declared
    // immediately after the settings store it persists into, so member
    // destruction order guarantees the QSettings-backed AppSettings outlives
    // the audio service (T-05-50: uninitialize audio, then sync settings).
    // Construction is silent and device-lazy — no audio device opens until a
    // chime actually plays.
    std::unique_ptr<MentionChime> mentionChime_;
    std::unique_ptr<TabListModel> tabModel_;
    // 03-03 Task 3: the two emote-catalog objects live beside the engine —
    // the provider holds a non-owning repository pointer, and the catalog's
    // in-flight replies are closed BEFORE the engine is torn down.
    std::unique_ptr<EmoteRepository> emoteRepository_;
    std::unique_ptr<EmoteCatalog> emoteCatalog_;
    // 05-22 (POLH-02 / D5-25): the engine owns the image provider; this is a
    // NON-owning handle so the proxy cache callback can flush its QNAM pool.
    // Cleared the moment the engine (and with it the provider) is torn down.
    EmoteImageProvider *emoteProvider_ = nullptr;
    // 03-04: the picker model is a read-only view of the repository above.
    // Declared before engine_ so it outlives every QML binding (the engine is
    // reset first in teardown) but dies before the repository it reads.
    std::unique_ptr<EmotePickerModel> emotePickerModel_;
    std::unique_ptr<QQmlApplicationEngine> engine_;

    struct SoakTabObservation {
        QString slug;
        QString role;
        ChatSource *source = nullptr;
        qint64 liveRowsInserted = 0;
        qint64 lastSampledLiveRowsInserted = 0;
    };
    QVector<SoakTabObservation> soakObservations_;
    QTimer *soakSampleTimer_ = nullptr;
    // 07-03 (T-07-09): the tabsChanged handler below can re-enter the failure
    // path while a divergence is being reported. It is disconnected before the
    // deferred exit so teardown cannot trigger a second diagnostic.
    QMetaObject::Connection soakTabsChangedConnection_;
    // One-shot latch: the divergence path prints and requests exit once.
    SoakFailureGuard soakFailureReported_;
    qint64 soakStartedAtMs_ = 0;
    qint64 soakLastSampleAtMs_ = 0;
    int soakSampleIndex_ = 0;
    bool soakFinalPrinted_ = false;
    bool qmlLoadFailed_ = false;
    bool diagnosticStartupFailed_ = false;
    // teardown() runs from aboutToQuit on the normal path and from the
    // destructor on every early-return path (qml load failure, soak startup
    // refusal) where exec() is never entered. The latch makes it idempotent.
    bool tornDown_ = false;
};

} // namespace whisper
