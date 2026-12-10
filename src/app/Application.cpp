#include "app/Application.h"

#include "app/AppSettings.h"
#include "app/ProxyCacheInvalidator.h"
#include "app/ProxyController.h"
#include "app/SoakRegistry.h"
#include "app/TabListModel.h"
#include "app/UpdateController.h"
#include "audio/MentionChime.h"
#include "auth/AuthController.h"
#include "chat/ChatMessageModel.h"
#include "chat/ChatSource.h"
#include "chat/Mention.h"
#include "emotes/EmoteCatalog.h"
#include "emotes/EmoteImageProvider.h"
#include "emotes/EmoteItem.h"
#include "emotes/EmotePickerModel.h"
#include "emotes/EmoteRepository.h"
#include "emotes/KickEmoteDefaults.h"
#include "kick/KickChatSource.h"
#include "kick/KickRest.h"
#include "mock/MockChatSource.h"
#include "ui/ThemeController.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QGuiApplication>
#include <QNetworkProxy>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSettings>
#include <QTimer>
#include <QWindow>

#include <cstdio>

#include <functional>
#include <limits>
#include <new>

namespace whisper {

namespace {
// --smoke quit delay per scenario: long enough for each scripted sequence
// to complete end-to-end (gap: 400ms connect + 3s stream + 8s reconnect;
// sustained: loss + first backoff retry; events: three timed rows, last
// at 1800ms), every one under the 30s verify budget.
int smokeQuitDelayMs(const QString &scenario)
{
    if (scenario == QStringLiteral("gap")) {
        return 14000;
    }
    if (scenario == QStringLiteral("sustained")) {
        return 7000;
    }
    if (scenario == QStringLiteral("fail-lookup")) {
        return 3000;
    }
    if (scenario == QStringLiteral("quiet")) {
        return 2000;
    }
    if (scenario == QStringLiteral("events")) {
        return 5000;
    }
    // 02-03 joins: history needs the page (400ms connect + 700ms fetch) to
    // land plus a few live rows below it; backfill-fail needs the failed
    // fetch (400ms + 900ms), the hint's dwell (1300ms), and the live rows
    // that clear it — both well under the 30s verify budget.
    if (scenario == QStringLiteral("history")) {
        return 5000;
    }
    if (scenario == QStringLiteral("backfill-fail")) {
        return 5500;
    }
    return 2500; // steady
}

// 05-21: the diagnostic transcript's state vocabulary. "Failed" is a label the
// transcript layers over the seam's UNCHANGED State enum (a failed lookup is
// Idle underneath); every other row prints its real connection state.
QString tabRestoreStateLabel(ChatSource::State state)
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
} // namespace

Application::Application(const ApplicationOptions &options)
    : options_(options)
{
    init();
}

Application::~Application()
{
    // aboutToQuit never fires on the early-return paths where main() skips
    // exec() (a QML load failure, or a soak startup refusal that happens
    // AFTER real sources opened). Without this the live KickChatSource would
    // be destroyed with stopping_ == false (an assertion abort in debug) and
    // the settings/auth flush would be skipped. Idempotent via tornDown_.
    teardown();
}

bool Application::persistCurrentTabs(const char *context)
{
    if (!appSettings_->saveTabs(tabModel_->openSlugs(), tabModel_->activeSlug())) {
        qWarning() << "Application::persistCurrentTabs: tab persistence failed"
                   << context << appSettings_->errorMessage();
        return false;
    }
    return true;
}

void Application::init()
{
    // 0) settings — the one typed façade (05-03/POLH-02). main() has already
    //    applied the selected profile's org/app identity (and tests install
    //    their isolated namespace first), so this is the earliest point a
    //    QSettings scope can be opened safely. Everything below reads settings
    //    through this object.
    appSettings_ = std::make_unique<AppSettings>();

    // 0.4) the ONE global SOCKS5 route (05-22, POLH-02 / D5-24/D5-25/D5-27).
    //      Constructed immediately after the settings store it reads and
    //      BEFORE AuthController::restore(), the catalog fetches, the tab
    //      registry and the engine: Qt resolves a socket's proxy when the
    //      connection is created, so the persisted route must be in place
    //      before anything can open one (T-05-54). The probe is the isolated
    //      KickRest adapter — it neither inherits the live route nor touches
    //      persisted settings. A changed apply clears every proxy-routed pool
    //      and only then reconnects every tab through fresh sources.
    proxyProbe_ = std::make_unique<kick::KickRest>();
    proxyController_ = std::make_unique<ProxyController>(
        appSettings_.get(),
        [this](const ProxyConfig &config, std::function<void(ProxyProbeResult)> done) {
            // The candidate is built here, once, from the validated config:
            // QML never constructs a QNetworkProxy and the port is already the
            // normalized quint16 the proxy properties require.
            QNetworkProxy candidate(QNetworkProxy::Socks5Proxy, config.host,
                                    config.port);
            if (!config.username.isEmpty()) {
                candidate.setUser(config.username);
                candidate.setPassword(config.password);
            }
            // The neutral protocol outcome maps 1:1 into the one app-owned
            // result; no protocol type leaks past this adapter.
            proxyProbe_->probeProxy(
                candidate,
                [done = std::move(done)](kick::ProxyProbeOutcome outcome) {
                    done(ProxyController::resultFromOutcome(outcome));
                });
        },
        [this] { clearProxyCaches(); },
        [this] {
            // Reconnect-all runs ONLY after every clear returned (the
            // controller invokes these callbacks in that order). reopenAll
            // stops and disposes each source, reopens through the injected
            // factory and restores order/active — a restart is never required.
            if (tabModel_) {
                tabModel_->reopenAll();
            }
        });
    // No probe at startup: there is no live route to protect yet.
    proxyController_->applyStartup();

    // 0.5) mention audio — the ONE production mention sound service (05-20,
    //      MENT-01). Constructed immediately after the settings store it
    //      persists into and before AuthController, every network owner and
    //      the QML engine, so no consumer can observe it missing. Its
    //      commit/clear callbacks are the ONLY persistence path the later
    //      choose/remove actions use, and they target this same AppSettings.
    //      Construction never opens an audio device (device-lazy in
    //      MentionChime); the startup selection restores the persisted
    //      custom-or-bundled choice truthfully, so a deleted/corrupt/foreign
    //      stored path selects the bundled chime and reports the fallback.
    mentionChime_ = std::make_unique<MentionChime>();
    mentionChime_->setPathCommitCallback([this](const QString &path) {
        return appSettings_->setCustomSoundPath(path);
    });
    mentionChime_->setClearCommitCallback(
        [this] { return appSettings_->clearCustomSoundPath(); });
    mentionChime_->setCustomSoundPath(appSettings_->customSoundPath());
    // 05-06 (D5-16): the persisted volume is the one the chime uses from the
    // first preview onward — a fresh process must not ignore a stored 30.
    mentionChime_->setVolume(appSettings_->alertVolume());

    // 0.6) updater (261209-bs8) — the one GitHub-release conversation. It has
    //      no settings or audio dependency, and it stays inert until init's
    //      tail calls start() on a real interactive launch.
    updateController_ = std::make_unique<UpdateController>();

    // 1) controller — settings I/O ready before anything reads or writes it.
    ThemeController *controller = ThemeController::instance();

    // 1.5) identity — the DPAPI-wrapped session is restored before the engine
    //      loads, so the first QML binding already sees the truthful state.
    //      A corrupt/absent blob simply leaves the app signed out.
    auth::AuthController *auth = auth::AuthController::instance();
    auth->restore();

    // 2) the tab registry — the same useMock branch as the single-source
    //    shell, injected as a FACTORY so TabListModel itself never includes
    //    kick/ (the seam swap stays in the composition root; the mock-first
    //    payoff of D-01/D-02/D-04 now extends to N tabs — the window still
    //    cannot tell the sources apart).
    const TabListModel::SourceFactory sourceFactory = [auth, options = options_]() {
        std::unique_ptr<ChatSource> created;
        if (options.useMock) {
            auto mock = std::make_unique<MockChatSource>();
            mock->setScenario(options.mockScenario);
            // 05-21: the selective offline failure target rides the options
            // into every mock source the diagnostic opens.
            mock->setFailureSlug(options.mockFailureSlug);
            created = std::move(mock);
        } else {
            auto real = std::make_unique<kick::KickChatSource>();
            // 04-02: the authenticated write seam reads the CURRENT token at
            // request time and gets exactly one refresh on a 401. AuthController
            // stays in auth/; the source only sees plain callables.
            real->setTokenProvider([auth] { return auth->accessToken(); });
            real->setRefreshHandler([auth](std::function<void(bool)> done) {
                auth->refreshIfNeeded(std::move(done));
            });
            // 04-05 (SEND-02 amendment): the optimistic send row is authored
            // under the signed-in identity. Seeded at creation; re-applied
            // below when the identity changes mid-session (sign-in with a
            // channel already open).
            real->setSelfIdentity(auth->displayName(), auth->userId());
            created = std::move(real);
        }
        // 05-04 (MENT-01, D5-09): the mention identity is TokenStore-owned —
        // seeded here so the first row a tab receives can already classify.
        // Every source model (mock included) gets the same context; the model
        // never touches auth/ itself.
        MentionContext mention;
        mention.identity.displayName = auth->displayName();
        mention.identity.userId = auth->userId();
        mention.identity.signedIn = auth->signedIn();
        created->model()->setMentionContext(mention);
        return created;
    };
    tabModel_ = std::make_unique<TabListModel>(sourceFactory);

    // 05-06 (MENT-01, D5-12/D5-13): the away gate lives in TabListModel
    // (row.active + windowFocused_); this is the ONLY place a mention becomes
    // an audio request. Enabled is authoritative at play time, the persisted
    // volume is applied immediately before playback, and each signal plays
    // independently — bursts are never coalesced. History/own rows never reach
    // this handler (Plan 04 emits mentionDetected for qualifying Live rows
    // only), so no extra classification exists anywhere.
    tabModel_->setMentionAlertHandler([this](const QString &) {
        if (!appSettings_->alertEnabled()) {
            return;
        }
        mentionChime_->setVolume(appSettings_->alertVolume());
        mentionChime_->play();
    });

    // 04-05: a late identity (sign-in/out while a Kick tab is open) must reach
    // every live source, so the NEXT send is authored correctly. The registry
    // hands us the base pointers; the kick/ cast lives HERE, in the
    // composition root — TabListModel never learns kick/ exists.
    // 05-04: the same change re-aims mention classification for FUTURE rows
    // only (D5-17) while preserving each model's session own-send ids.
    const auto reapplyIdentity = [this, auth] {
        tabModel_->forEachSource([auth](ChatSource *source) {
            MentionIdentity identity;
            identity.displayName = auth->displayName();
            identity.userId = auth->userId();
            identity.signedIn = auth->signedIn();
            source->model()->setMentionIdentity(identity);
            if (auto *kick = qobject_cast<kick::KickChatSource *>(source)) {
                kick->setSelfIdentity(auth->displayName(), auth->userId());
            }
        });
    };
    QObject::connect(auth, &auth::AuthController::displayNameChanged, tabModel_.get(),
                     reapplyIdentity);
    QObject::connect(auth, &auth::AuthController::userIdChanged, tabModel_.get(),
                     reapplyIdentity);

    // D2-03's write path (formerly owned by Main.qml:141-143): a row's
    // FIRST Connected persists its slug as the relaunch channel; a
    // lookup-failed row never overwrites it. The registry guarantees
    // exactly-once per row.
    QObject::connect(tabModel_.get(), &TabListModel::channelConnected,
                     controller, &ThemeController::saveLastChannel);

    // 05-08 (D5-21, POLH-02): ordered workspace persistence. The registry
    // publishes ONE notification per coherent tab mutation, so every accepted
    // open/close/move/select stores the exact current order + active slug —
    // not only at quit. Smoke runs drive one synthetic tab and must never
    // overwrite the user's real workspace, so they skip this path entirely.
    if (!options_.smoke) {
        QObject::connect(tabModel_.get(), &TabListModel::tabsChanged,
                         tabModel_.get(), [this] {
            persistCurrentTabs("tabsChanged");
        });
    }

    // D2-06 (02-01 Task 3): the process-level focus authority drives the
    // badge rule — while the whole window is focused, the active row
    // skips accrual. T-02-05 accepted this source: applicationState is
    // shaped by the window manager, never by external input.
    QObject::connect(qGuiApp, &QGuiApplication::applicationStateChanged,
                     tabModel_.get(), [this](Qt::ApplicationState state) {
                         tabModel_->setWindowFocused(state == Qt::ApplicationActive);
                     });
    // The initial state, before any transition fires.
    tabModel_->setWindowFocused(QGuiApplication::applicationState()
                                == Qt::ApplicationActive);

    // D-17 launch-honor: a persisted raw-frames opt-in carries across
    // launches — applied to the registry BEFORE any tab opens, so not one
    // frame slips past the corpus. A failed start shuts the runtime down and
    // attempts the matching durable off exactly once. If that write refuses,
    // keep the true preference for a relaunch retry and report the refusal
    // without paths, frame data, or a false saved-off claim.
    if (appSettings_->rawFramesEnabled()
        && !tabModel_->setRawFrameRecordingEnabled(true)
        && !appSettings_->setRawFramesEnabled(false)) {
        qWarning() << "Application: raw-frame recording is off for this session, "
                      "but the setting could not be saved";
    }

    // 3) engine — Basic style is the Controls base per the UI-SPEC.
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    engine_ = std::make_unique<QQmlApplicationEngine>();
    engine_->rootContext()->setContextProperty(QStringLiteral("tabModel"), tabModel_.get());
    // 05-03: the one settings instance every later Settings/display surface
    // reads. Bound beside tabModel, before loadFromModule, so no control can
    // observe a missing `appSettings` on first binding.
    engine_->rootContext()->setContextProperty(QStringLiteral("appSettings"),
                                               appSettings_.get());
    // 05-20 (MENT-01): the one mention service, bound beside appSettings
    // BEFORE loadFromModule — Plan 06's alert trigger and Settings sound row
    // bind to this same instance, and no control can observe a missing
    // `mentionChime` on first binding. Plan 06 installs the playback wiring;
    // this plan owns nothing beyond the lifecycle and the context property.
    engine_->rootContext()->setContextProperty(QStringLiteral("mentionChime"),
                                               mentionChime_.get());
    // 05-22 (POLH-02, D5-18/D5-26/D5-27): the one global proxy policy the
    // Network settings section drives. Bound before loadFromModule so no
    // control can observe a missing `proxyController` on first binding.
    engine_->rootContext()->setContextProperty(QStringLiteral("proxyController"),
                                               proxyController_.get());
    // 261209-bs8: the one updater the bottom update bar drives. Bound before
    // loadFromModule so Main.qml's UpdateBar never observes it missing.
    engine_->rootContext()->setContextProperty(QStringLiteral("updateController"),
                                               updateController_.get());
    // 04-01: the identity singleton is exposed beside tabModel; Main.qml binds
    // AuthButton.auth to this property (a binding, never onCompleted).
    engine_->rootContext()->setContextProperty(QStringLiteral("authController"), auth);
    // Smoke runs are Application-driven and deterministic: QML's reopening
    // machinery stays out of the way while --smoke drives the open.
    engine_->rootContext()->setContextProperty(QStringLiteral("smokeMode"), options_.smoke);

    // 03-03 Task 3: the catalog and its index are created beside the one
    // `image://emote` provider. The provider sees the repository through a
    // non-owning pointer; Application owns both and outlives the engine.
    emoteRepository_ = std::make_unique<EmoteRepository>();
    // 2026-12-07: Kick's built-in Global/Emojis emotes are bundled, not
    // fetched, so the Kick tab is populated on the first paint and survives a
    // channel switch. This is local resource data — no network, no credentials
    // — so every mode (including smoke/soak) seeds it.
    emoteRepository_->setNativeDefaults(KickEmoteDefaults::defaultNames());
    emoteCatalog_ = std::make_unique<EmoteCatalog>(emoteRepository_.get());

    // 03-04 Task 1: one picker view over that repository, exposed beside
    // tabModel before loadFromModule. Application owns it; engine teardown
    // runs first, so no QML binding can outlive the model it reads.
    emotePickerModel_ = std::make_unique<EmotePickerModel>();
    emotePickerModel_->setRepository(emoteRepository_.get());
    engine_->rootContext()->setContextProperty(QStringLiteral("emotePickerModel"),
                                               emotePickerModel_.get());

    // The one emote frame store: the same object serves image:// QML requests
    // (badges/picker still use Image) and is the paint source for EmoteItem.
    // Registered before loadFromModule so the first delegate can resolve a
    // clip, and owned by the engine so teardown aborts every in-flight GET.
    auto *emoteProvider = new EmoteImageProvider();
    emoteProvider->setRepository(emoteRepository_.get());
    // 05-22 (POLH-02 / D5-25): a non-owning handle for the proxy cache flush.
    // The engine owns the provider; teardown clears this pointer the moment the
    // engine (and the provider with it) is destroyed.
    emoteProvider_ = emoteProvider;
    engine_->addImageProvider(QStringLiteral("emote"), emoteProvider);
    // 03.3: inline emotes are painted by EmoteItem from the decoded clip, not
    // re-requested per frame through image://. Bind the store the item reads.
    EmoteItem::setSharedStore(emoteProvider);

    // Both chat seams are chat-OWNED: ChatMessageModel holds plain callables
    // and never includes emotes/. Bind them to every tab's model — including
    // rows opened later — BEFORE the engine loads the first delegate. The
    // native-name observer is the ONLY production seed for native picker
    // rows (LOCKED DECISION 3); it runs when a live/history message is
    // enqueued, never from a QML data()/role read.
    const auto injectEmoteHooks = [this](const QModelIndex &, int first, int last) {
        for (int row = first; row <= last; ++row) {
            auto *source = tabModel_->data(tabModel_->index(row), TabListModel::SourceRole)
                               .value<ChatSource *>();
            if (!source) {
                continue;
            }
            bindChatEmoteHooks(source->model(), emoteCatalog_.get(),
                               emoteRepository_.get(), emotePickerModel_.get());
        }
    };
    QObject::connect(tabModel_.get(), &QAbstractItemModel::rowsInserted, tabModel_.get(),
                     injectEmoteHooks);
    injectEmoteHooks(QModelIndex(), 0, tabModel_->rowCount() - 1);

    if (!options_.smoke && !options_.soakStartupCheck) {
        // Global set is fetched once. Channel sets follow the ACTIVE tab; the
        // numeric Kick user id comes from the three-ID lookup wrapper, never
        // from a chatroom id. Smoke runs are offline and skip both fetches.
        emoteCatalog_->fetchGlobalSet([this](CatalogSetResult result) {
            if (result.has_value()) {
                emoteRepository_->setGlobalSet(QStringLiteral("global"), *result);
                emotePickerModel_->refresh();
            }
        });
        QObject::connect(tabModel_.get(), &TabListModel::activeSlugChanged, tabModel_.get(),
                         [this] {
            const QString slug = tabModel_->activeSlug();
            if (slug.isEmpty()) {
                emoteRepository_->clearChannelSet();
                emoteRepository_->clearNativeNames();
                emotePickerModel_->refresh();
                return;
            }
            // 03.4: the native Kick set follows the same active-tab rule as the
            // 7TV channel set. Without it the picker could only show natives
            // that already appeared in chat, so a fresh channel looked 7TV-only.
            emoteCatalog_->fetchKickNativeSet(slug, [this, slug](NativeSetResult natives) {
                if (!natives.has_value() || tabModel_->activeSlug() != slug) {
                    return; // a stale answer must never replace the current tab
                }
                QHash<QString, QString> names;
                names.reserve(natives->size());
                for (const NativeEmote &emote : *natives) {
                    names.insert(emote.id, emote.name);
                }
                emoteRepository_->setNativeNames(names);
                emotePickerModel_->refresh();
            });
            emoteCatalog_->resolveUserId(slug, [this, slug](ChannelIdResult id) {
                if (!id.has_value() || tabModel_->activeSlug() != slug) {
                    return; // a stale lookup must never replace the current tab
                }
                emoteCatalog_->fetchChannelSet(*id, [this, slug](CatalogSetResult set) {
                    if (set.has_value() && tabModel_->activeSlug() == slug) {
                        emoteRepository_->setChannelSet(slug, *set);
                        emotePickerModel_->refresh();
                    }
                });
            });
        });
    }

    // aboutToQuit is connected BEFORE the engine loads (Pitfall-6 discipline).
    // IN-01: bind the connection to a receiver whose lifetime bounds it.
    // Application is NOT a QObject (the review's `this` form cannot compile),
    // so use tabModel_.get(): it outlives engine_ in member destruction
    // order, and teardown() does NOT delete it — unlike engine_, which
    // teardown() resets, so binding to the engine would delete the receiver
    // inside its own slot.
    QObject::connect(qApp, &QCoreApplication::aboutToQuit, tabModel_.get(),
                     [this] { teardown(); });

    engine_->loadFromModule(QStringLiteral("Whisper"), QStringLiteral("Main"));
    if (engine_->rootObjects().isEmpty()) {
        // Fail FAST and visibly: a GUI-subsystem binary's qCritical is
        // invisible (OutputDebugString only), so the error is also printed
        // to stderr like every diagnostic in this project, and the flag
        // makes main() return 1 without entering exec() — an exit()
        // before exec() is reset by the loop and would hang the app in a
        // windowless event loop forever.
        std::fprintf(stderr, "Failed to load Main.qml from module Whisper\n");
        std::fflush(stderr);
        qCritical() << "Failed to load Main.qml from module Whisper";
        qmlLoadFailed_ = true;
        return;
    }

    // The initial tab(s) open from C++, never from QML. 05-08 (D5-21/D5-22):
    // restore the FULL ordered workspace before anything can claim the empty
    // state; a restore-off, empty or unusable list still reproduces the
    // single-channel D2-03 launch. Under --smoke ONLY the mock scenario
    // channel opens, so a stored slug and --smoke can never create two tabs.
    if (!options_.soakSlugs.isEmpty()) {
        // 05-11: the soak owns an explicit empty, restore-off registry. It does
        // not pass through Plan 08's restore or last-channel fallback.
        (void)startSoakSession();
    } else if (options_.smoke) {
        // Suspended: a smoke run must not overwrite the real workspace. The
        // launch is "restored" from its own script so the shell's focus gate
        // is satisfied deterministically.
        tabModel_->setPersistenceSuspended(true);
        tabModel_->openChannel(QStringLiteral("whisper-dev"));
        tabModel_->completeLaunchRestore();
        scheduleSmokeQuit();
    } else {
        // Intermediate opens are suspended so ONE final state is written,
        // never one write per restored tab.
        tabModel_->setPersistenceSuspended(true);
        if (appSettings_->restoreTabsOnLaunch()) {
            const QStringList stored = appSettings_->openTabs();
            for (const QString &slug : stored) {
                // openChannel trims/lowercases, rejects a syntactically
                // invalid slug (no row), dedupes a repeated slug onto the
                // existing row, and lets a lookup failure stay a normal
                // failed tab. No cap is applied (D5-21 owner decision), and a
                // corrupt entry can never abort the launch.
                tabModel_->openChannel(slug);
            }
        }
        if (tabModel_->rowCount() == 0) {
            // D5-22: restore off, an empty list, or a list with no usable
            // entry all reproduce today's single-channel launch exactly.
            const QString last = controller->lastChannelSlug();
            if (!last.isEmpty()) {
                // A corrupt stored slug is rejected by the CONN-01 guard with
                // no row and no source (D2-03's read path is as guarded as the
                // write).
                tabModel_->openChannel(last);
            }
        } else {
            // Reselect the stored active tab when it survived validation.
            const QString wanted = appSettings_->activeTab().trimmed().toLower();
            if (!wanted.isEmpty()) {
                for (int row = 0; row < tabModel_->rowCount(); ++row) {
                    const QString slug =
                        tabModel_->data(tabModel_->index(row, 0),
                                        TabListModel::SlugRole)
                            .toString();
                    if (slug == wanted) {
                        tabModel_->select(row);
                        break;
                    }
                }
            }
        }
        tabModel_->setPersistenceSuspended(false);
        // Persist the final workspace even when nothing was restored. A
        // refusal is reported without changing the live model or claiming the
        // workspace is durable; launch completion still owns focus/UI ordering.
        persistCurrentTabs("launch-final");
        // Only now may the shell's empty-state/add-field focus logic run.
        tabModel_->completeLaunchRestore();

        // 05-21 (POLH-02): the offline process-restart diagnostic runs AFTER
        // the real launch restore, so write mode mutates the same registry
        // state a production launch produced, and read mode reports exactly
        // what production restore did. Neither path changes production
        // semantics — they only add a transcript and a quit.
        if (options_.tabRestoreWrite) {
            runTabRestoreWriteDiagnostic();
        } else if (options_.tabRestoreRead) {
            scheduleTabRestoreTranscript();
        } else if (options_.proxyRuntimeSmoke) {
            // 05-22: the real-source half of the proxy isolation proof. Runs
            // after the same launch restore production performs, so the route
            // printed is the one every socket in this process inherits.
            scheduleProxyRuntimeTranscript();
        }
    }

    // 261209-bs8: only a real interactive launch talks to GitHub. Smoke, mock,
    // soak and every diagnostic transcript stay deterministic and offline;
    // none of them schedules an update check.
    const bool diagnosticLaunch = options_.smoke || options_.useMock
        || !options_.soakSlugs.isEmpty() || options_.soakStartupCheck
        || options_.tabRestoreWrite || options_.tabRestoreRead
        || options_.proxyRuntimeSmoke;
    if (!diagnosticLaunch) {
        updateController_->start();
    }
}

SoakRegistrySnapshot Application::soakRegistrySnapshot() const
{
    SoakRegistrySnapshot snapshot;
    if (!tabModel_) {
        return snapshot;
    }

    snapshot.openSlugs = tabModel_->openSlugs();
    snapshot.activeSlug = tabModel_->activeSlug();
    snapshot.sources.reserve(tabModel_->rowCount());
    for (int row = 0; row < tabModel_->rowCount(); ++row) {
        const QModelIndex index = tabModel_->index(row, 0);
        const QString slug =
            tabModel_->data(index, TabListModel::SlugRole).toString();
        auto *source =
            tabModel_->data(index, TabListModel::SourceRole).value<ChatSource *>();
        const QString role = row == 0   ? QStringLiteral("live")
                              : row == 1 ? QStringLiteral("quiet")
                              : row == 2 ? QStringLiteral("offline-or-unknown")
                                         : QStringLiteral("unexpected");
        qint64 insertions = 0;
        for (const SoakTabObservation &observation : soakObservations_) {
            if (observation.source == source && observation.slug == slug) {
                insertions = observation.liveRowsInserted;
                break;
            }
        }
        snapshot.sources.push_back(
            {slug, role, source,
             source ? source->state() : ChatSource::State::Idle,
             source ? source->statusKnown() : false,
             source ? source->isLive() : false,
             source ? source->model()->rowCount() : 0, insertions});
    }
    return snapshot;
}

bool Application::validateSoakRegistry(QString *reason) const
{
    return validateSoakRegistrySnapshot(options_.soakSlugs, soakRegistrySnapshot(),
                                        reason);
}

void Application::connectSoakSource(SoakTabObservation &observation)
{
    if (!observation.source) {
        return;
    }
    QObject::connect(observation.source->model(), &ChatMessageModel::contentRowsInserted,
                     observation.source,
                     [this, slug = observation.slug, source = observation.source](int rows) {
        if (rows <= 0) {
            return;
        }
        for (auto &entry : soakObservations_) {
            if (entry.slug == slug && entry.source == source) {
                // This signal is emitted before trimToCap(), so the cumulative
                // observation remains uncapped even after the 1000-row ring turns.
                entry.liveRowsInserted += rows;
                break;
            }
        }
    });
}

void Application::reconcileSoakSources()
{
    QString reason;
    if (!validateSoakRegistry(&reason)) {
        failSoakRegistry(reason);
        return;
    }
    if (soakObservations_.size() != 3) {
        soakObservations_.clear();
        soakObservations_.reserve(3);
        for (int row = 0; row < 3; ++row) {
            soakObservations_.push_back({options_.soakSlugs.at(row),
                                         row == 0 ? QStringLiteral("live")
                                                  : (row == 1 ? QStringLiteral("quiet")
                                                              : QStringLiteral("offline-or-unknown")),
                                         nullptr, 0, 0});
        }
    }
    for (int row = 0; row < 3; ++row) {
        auto *source = tabModel_->data(tabModel_->index(row, 0), TabListModel::SourceRole)
                           .value<ChatSource *>();
        SoakTabObservation &observation = soakObservations_[row];
        if (observation.source != source) {
            // A fresh source starts a fresh uncapped counter. Registry identity
            // is validated first, so this can never silently move a count to a
            // different role.
            observation.source = source;
            observation.liveRowsInserted = 0;
            observation.lastSampledLiveRowsInserted = 0;
            connectSoakSource(observation);
        }
    }
}

void Application::failSoakStartup(const QString &reason)
{
    diagnosticStartupFailed_ = true;
    std::fprintf(stderr, "soak: startup-failed reason=%s\n", qUtf8Printable(reason));
    std::fflush(stderr);
}

void Application::failSoakRegistry(const QString &reason)
{
    // 07-03 (T-07-09): one diagnostic and one exit request, ever. The previous
    // form called exit(4) synchronously from inside signal dispatch, where a
    // re-entrant tabsChanged could run the whole block again during teardown.
    const SoakFailureGuard::Step step = soakFailureReported_.fail();
    if (!step.printDiagnostics) {
        return;
    }

    const QStringList lines =
        soakRegistryDivergenceLines(reason, options_.soakSlugs,
                                    soakRegistrySnapshot());
    for (const QString &line : lines) {
        std::fprintf(stderr, "%s\n", qUtf8Printable(line));
    }
    std::fflush(stderr);

    if (!step.requestExit) {
        return;
    }

    // Drop the registry handler first: the exit runs on a clean event-loop
    // turn, and nothing it changes may re-enter this path.
    if (soakTabsChangedConnection_) {
        QObject::disconnect(soakTabsChangedConnection_);
        soakTabsChangedConnection_ = QMetaObject::Connection();
    }
    QTimer::singleShot(0, QCoreApplication::instance(), [] {
        if (QCoreApplication *app = QCoreApplication::instance()) {
            app->exit(4);
        }
    });
}

bool Application::startSoakSession()
{
    if (!options_.profileSupplied || options_.soakSlugs.size() != 3
        || options_.soakMinutes < 120
        || qint64(options_.soakMinutes) * 60000LL > std::numeric_limits<int>::max()) {
        failSoakStartup(QStringLiteral("invalid soak options or missing explicit isolated profile"));
        return false;
    }

    tabModel_->setPersistenceSuspended(true);
    while (tabModel_->rowCount() > 0) {
        tabModel_->closeRow(tabModel_->rowCount() - 1);
    }

    // Explicitly replace the stored registry with an empty one. The true->false
    // transition forces a real restoreOnLaunch=false write even if a caller
    // reused a profile that already had restore off.
    if (!persistCurrentTabs("soak-reset")
        || !appSettings_->setRestoreTabsOnLaunch(true)
        || !appSettings_->setRestoreTabsOnLaunch(false)
        || !appSettings_->openTabs().isEmpty() || !appSettings_->activeTab().isEmpty()
        || appSettings_->restoreTabsOnLaunch()) {
        failSoakStartup(QStringLiteral("could not establish an empty restore-off registry"));
        return false;
    }

    for (const QString &slug : options_.soakSlugs) {
        if (!tabModel_->openChannel(slug)) {
            failSoakStartup(QStringLiteral("failed to open role %1").arg(slug));
            return false;
        }
    }
    for (int row = 0; row < tabModel_->rowCount(); ++row) {
        if (tabModel_->data(tabModel_->index(row, 0), TabListModel::SlugRole).toString()
            == options_.soakSlugs.constFirst()) {
            tabModel_->select(row);
            break;
        }
    }

    tabModel_->setPersistenceSuspended(false);
    if (!persistCurrentTabs("soak-final")) {
        failSoakStartup(QStringLiteral("could not persist the exact three-role registry"));
        return false;
    }
    QString reason;
    if (!validateSoakRegistry(&reason)) {
        failSoakStartup(reason);
        return false;
    }

    tabModel_->completeLaunchRestore();
    reconcileSoakSources();
    soakTabsChangedConnection_ =
        QObject::connect(tabModel_.get(), &TabListModel::tabsChanged, tabModel_.get(),
                         [this] {
                             QString divergence;
                             if (!validateSoakRegistry(&divergence)) {
                                 failSoakRegistry(divergence);
                                 return;
                             }
                             reconcileSoakSources();
                         });

    soakStartedAtMs_ = QDateTime::currentMSecsSinceEpoch();
    soakLastSampleAtMs_ = soakStartedAtMs_;
    printSoakStart();

    if (options_.soakStartupCheck) {
        // One event-loop turn proves the same open/save path without claiming
        // any long-session evidence. Catalog fetches were skipped above.
        QTimer::singleShot(0, QCoreApplication::instance(), [this] {
            printSoakFinal();
            QCoreApplication::instance()->quit();
        });
    } else {
        soakSampleTimer_ = new QTimer(tabModel_.get());
        soakSampleTimer_->setInterval(60'000);
        QObject::connect(soakSampleTimer_, &QTimer::timeout, tabModel_.get(),
                         [this] { printSoakSample(); });
        soakSampleTimer_->start();
        QTimer::singleShot(options_.soakMinutes * 60'000, QCoreApplication::instance(), [this] {
            // If the event loop was busy when the periodic timer fell due, the
            // quit turn still records the end window rather than losing the
            // midpoint/end insertion evidence.
            if (QDateTime::currentMSecsSinceEpoch() - soakLastSampleAtMs_ >= 60'000) {
                printSoakSample();
            }
            printSoakFinal();
            QCoreApplication::instance()->quit();
        });
    }
    return true;
}

void Application::printSoakStart()
{
    std::fprintf(stdout,
                 "soak: start tabs=3 persisted=0 restore=off isolated=yes duration=%d roles=%s\n",
                 options_.soakMinutes,
                 qUtf8Printable(options_.soakSlugs.join(QLatin1Char(','))));
    std::fflush(stdout);
}

void Application::printSoakSample()
{
    reconcileSoakSources();
    QString reason;
    if (!validateSoakRegistry(&reason)) {
        failSoakRegistry(reason);
        return;
    }

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const qint64 elapsedWindowMs = qMax<qint64>(1, now - soakLastSampleAtMs_);
    const QString windowSeconds = QString::number(elapsedWindowMs / 1000.0, 'f', 3);
    ++soakSampleIndex_;
    std::fprintf(stdout, "soak: sample=%d tabs=3 window-seconds=%s\n", soakSampleIndex_,
                 qUtf8Printable(windowSeconds));

    for (SoakTabObservation &observation : soakObservations_) {
        const ChatSource *source = observation.source;
        const QString connection = tabRestoreStateLabel(source->state());
        const QString statusKnown = source->statusKnown() ? QStringLiteral("yes")
                                                          : QStringLiteral("no");
        const QString isLive = source->isLive() ? QStringLiteral("yes")
                                                : QStringLiteral("no");
        const QString connected = source->state() == ChatSource::State::Connected
                                      ? QStringLiteral("yes")
                                      : QStringLiteral("no");
        const qint64 delta = qMax<qint64>(
            0, observation.liveRowsInserted - observation.lastSampledLiveRowsInserted);
        std::fprintf(stdout,
                     "soak: tab slug=%s role=%s connection=%s statusKnown=%s isLive=%s "
                     "connected=%s rows=%d liveRowsInserted=%s liveRowsInsertedDelta=%s "
                     "window-seconds=%s\n",
                     qUtf8Printable(observation.slug), qUtf8Printable(observation.role),
                     qUtf8Printable(connection), qUtf8Printable(statusKnown),
                     qUtf8Printable(isLive), qUtf8Printable(connected),
                     source->model()->rowCount(),
                     qUtf8Printable(QString::number(observation.liveRowsInserted)),
                     qUtf8Printable(QString::number(delta)), qUtf8Printable(windowSeconds));
        observation.lastSampledLiveRowsInserted = observation.liveRowsInserted;
    }
    soakLastSampleAtMs_ = now;
    std::fflush(stdout);
}

void Application::printSoakFinal()
{
    if (soakFinalPrinted_) {
        return;
    }
    reconcileSoakSources();
    QString reason;
    if (!validateSoakRegistry(&reason)) {
        failSoakRegistry(reason);
        return;
    }
    const QStringList persisted = appSettings_->openTabs();
    const QString persistedActive = appSettings_->activeTab();
    if (persisted != options_.soakSlugs || persistedActive != options_.soakSlugs.constFirst()
        || appSettings_->restoreTabsOnLaunch()) {
        failSoakRegistry(QStringLiteral(
            "persisted final registry mismatch: open=%1 active=%2 restore=%3")
                             .arg(persisted.join(QLatin1Char(',')), persistedActive,
                                  appSettings_->restoreTabsOnLaunch()
                                      ? QStringLiteral("on")
                                      : QStringLiteral("off")));
        return;
    }
    std::fprintf(stdout, "soak: final tabs=3 persisted=3 roles=%s active=%s\n",
                 qUtf8Printable(options_.soakSlugs.join(QLatin1Char(','))),
                 qUtf8Printable(options_.soakSlugs.constFirst()));
    std::fflush(stdout);
    soakFinalPrinted_ = true;
}

void Application::scheduleSmokeQuit()
{
    QTimer::singleShot(smokeQuitDelayMs(options_.mockScenario),
                        QCoreApplication::instance(),
                        [] { QCoreApplication::instance()->quit(); });
}

// 05-21 (POLH-02): the offline process-restart WRITE half. Everything here is a
// normal registry mutation routed through the normal persistence connection:
// closes (reset), opens, one move, one select. The 400ms mock connects have
// settled by the transcript delay, and quitting lets teardown write the final
// ordered workspace exactly as a user's quit would.
void Application::runTabRestoreWriteDiagnostic()
{
    // Deterministic workspace: the diagnostic owns its isolated profile, so
    // any rows the launch restore produced are closed through the normal
    // close path first. Persistence is suspended ONLY for this reset so the
    // transcript's own opens/move/select are the writes under test.
    tabModel_->setPersistenceSuspended(true);
    while (tabModel_->rowCount() > 0) {
        tabModel_->closeRow(tabModel_->rowCount() - 1);
    }
    tabModel_->setPersistenceSuspended(false);

    for (const QString &slug : options_.tabRestoreSlugs) {
        tabModel_->openChannel(slug);
    }

    // Move the first tab to the end through the registry's own reorder path.
    if (tabModel_->rowCount() > 1) {
        tabModel_->moveRows(QModelIndex(), 0, 1, QModelIndex(), tabModel_->rowCount());
    }

    // Reselect the last supplied slug — the active tab the next launch must
    // reselect.
    if (!options_.tabRestoreSlugs.isEmpty()) {
        const QString wanted = options_.tabRestoreSlugs.last();
        for (int row = 0; row < tabModel_->rowCount(); ++row) {
            if (tabModel_->data(tabModel_->index(row, 0), TabListModel::SlugRole)
                    .toString()
                == wanted) {
                tabModel_->select(row);
                break;
            }
        }
    }

    scheduleTabRestoreTranscript();
}

void Application::scheduleTabRestoreTranscript()
{
    QTimer::singleShot(1500, QCoreApplication::instance(), [this] {
        printTabRestoreTranscript();
        QCoreApplication::instance()->quit();
    });
}

void Application::printTabRestoreTranscript() const
{
    if (!tabModel_) {
        return;
    }
    const QString order = tabModel_->openSlugs().join(QLatin1Char(','));
    std::fprintf(stdout, "tab-restore: order=%s active=%s\n",
                 qUtf8Printable(order), qUtf8Printable(tabModel_->activeSlug()));
    for (int row = 0; row < tabModel_->rowCount(); ++row) {
        const QModelIndex index = tabModel_->index(row, 0);
        auto *source = tabModel_->data(index, TabListModel::SourceRole)
                           .value<ChatSource *>();
        const QString slug =
            tabModel_->data(index, TabListModel::SlugRole).toString();
        QString label = source ? tabRestoreStateLabel(source->state())
                               : QStringLiteral("Missing");
        QString reason;
        // "Failed" is printed ONLY when this retained source actually emitted
        // the lookup failure; every other row keeps its real state.
        if (auto *mock = qobject_cast<MockChatSource *>(source)) {
            const QString failure = mock->lookupFailureReason();
            if (!failure.isEmpty()) {
                label = QStringLiteral("Failed");
                reason = failure;
            }
        }
        std::fprintf(stdout, "tab-restore: row=%s state=%s reason=%s\n",
                     qUtf8Printable(slug), qUtf8Printable(label),
                     qUtf8Printable(reason));
    }
    std::fflush(stdout);
}

// 05-22 (D5-24/D5-27): the real-launch proxy diagnostic. It waits for a
// TERMINAL row state instead of a fixed delay: the receipt compares the
// proxy-off transcript against the no-proxy baseline, and "one run still
// Connecting, the other already Connected" would be a timing race, not a
// routing difference. 12s is the ceiling — a bogus endpoint may keep retrying
// forever, and that persistence is itself the evidence for the on run.
void Application::scheduleProxyRuntimeTranscript()
{
    constexpr qint64 kSettleCeilingMs = 12000;
    constexpr int kPollMs = 250;
    const qint64 startedMs = QDateTime::currentMSecsSinceEpoch();

    auto *timer = new QTimer(QCoreApplication::instance());
    timer->setInterval(kPollMs);
    QObject::connect(timer, &QTimer::timeout, timer,
                     [this, timer, startedMs] {
        bool settled = true;
        if (tabModel_) {
            for (int row = 0; row < tabModel_->rowCount(); ++row) {
                auto *source = tabModel_
                                   ->data(tabModel_->index(row, 0),
                                          TabListModel::SourceRole)
                                   .value<ChatSource *>();
                if (source == nullptr) {
                    continue;
                }
                const auto state = source->state();
                if (state == ChatSource::State::Connecting
                    || state == ChatSource::State::Reconnecting) {
                    settled = false;
                    break;
                }
            }
        }
        const bool expired =
            QDateTime::currentMSecsSinceEpoch() - startedMs >= kSettleCeilingMs;
        if (!settled && !expired) {
            return;
        }
        timer->stop();
        timer->deleteLater();
        printProxyRuntimeTranscript();
        QCoreApplication::instance()->quit();
    });
    timer->start();
}

void Application::printProxyRuntimeTranscript() const
{
    if (!tabModel_) {
        return;
    }
    // The route actually installed on the process — read back from Qt, not from
    // settings, so a half-applied or missing startup apply is visible.
    const QNetworkProxy applied = QNetworkProxy::applicationProxy();
    QString route;
    switch (applied.type()) {
    case QNetworkProxy::NoProxy:
        route = QStringLiteral("noproxy");
        break;
    case QNetworkProxy::Socks5Proxy:
        route = QStringLiteral("socks5:%1:%2")
                    .arg(applied.hostName())
                    .arg(applied.port());
        break;
    default:
        route = QStringLiteral("type:%1").arg(int(applied.type()));
        break;
    }
    std::fprintf(stdout, "proxy-runtime: applied=%s tabs=%d\n",
                 qUtf8Printable(route), tabModel_->rowCount());
    for (int row = 0; row < tabModel_->rowCount(); ++row) {
        const QModelIndex index = tabModel_->index(row, 0);
        auto *source =
            tabModel_->data(index, TabListModel::SourceRole).value<ChatSource *>();
        const QString slug =
            tabModel_->data(index, TabListModel::SlugRole).toString();
        const QString label = source ? tabRestoreStateLabel(source->state())
                                     : QStringLiteral("Missing");
        std::fprintf(stdout, "proxy-runtime: row=%s state=%s\n",
                     qUtf8Printable(slug), qUtf8Printable(label));
    }
    std::fflush(stdout);
}

void Application::clearProxyCaches()
{
    // One pass, fixed owner order, no secrets: the three direct hooks then
    // every per-tab Kick pool through the registry's own traversal.
    const QStringList owners = ProxyCacheInvalidator::clear(
        emoteCatalog_.get(), emoteProvider_, auth::AuthController::instance(),
        [this](const std::function<void(ChatSource *)> &visit) {
            if (tabModel_) {
                tabModel_->forEachSource(visit);
            }
        });
    for (const QString &owner : owners) {
        std::fprintf(stdout, "proxy-cache: %s\n", qUtf8Printable(owner));
    }
    std::fflush(stdout);
}

void Application::teardown()
{
    if (tornDown_) {
        return; // aboutToQuit already ran it; the destructor is a no-op then
    }
    tornDown_ = true;

    if (!options_.soakSlugs.isEmpty() && soakStartedAtMs_ > 0
        && !soakFinalPrinted_) {
        const qint64 elapsedMs =
            qMax<qint64>(0, QDateTime::currentMSecsSinceEpoch() - soakStartedAtMs_);
        std::fprintf(stderr,
                     "soak: early-exit elapsed-seconds=%s finalPrinted=no\n",
                     qUtf8Printable(QString::number(elapsedMs / 1000.0, 'f', 3)));
        std::fflush(stderr);
    }

    if (soakSampleTimer_) {
        soakSampleTimer_->stop();
        delete soakSampleTimer_;
        soakSampleTimer_ = nullptr;
    }

    // Capture window geometry while the root window still exists, then tear
    // down in the reverse order of construction.
    if (engine_ && !engine_->rootObjects().isEmpty()) {
        if (auto *window = qobject_cast<QQuickWindow *>(engine_->rootObjects().constFirst())) {
            const QString visibility =
                window->visibility() == QWindow::Maximized ? QStringLiteral("maximized")
                                                           : QStringLiteral("normal");
            ThemeController::instance()->saveWindowGeometry(window->x(), window->y(),
                                                            window->width(), window->height(),
                                                            visibility);
        }
    }

    // 0) stop the catalog first: close() aborts in-flight replies without
    //    firing callbacks, so no 7TV/Kick GET can outlive the QML engine.
    //    Clearing the index releases catalog rows owned by Application.
    if (emoteCatalog_) {
        emoteCatalog_->close();
    }
    if (emoteRepository_) {
        emoteRepository_->clear();
    }

    // 04-01: cancel the loopback wait and abort every identity reply BEFORE
    // the engine dies — no auth callback may outlive the QML scene.
    if (auto *auth = auth::AuthController::instance()) {
        auth->cancelLogin();
        auth->close();
    }

    // 261209-bs8: stop the updater before the scene it feeds disappears. Any
    // in-flight GitHub request is aborted; a verified installer that was
    // already launched is a separate detached process and is unaffected.
    updateController_->stop();

    // 1) the QML engine goes first - no QML may observe teardown.
    engine_.reset();

    // The engine owned the EmoteImageProvider that every EmoteItem bound as its
    // shared frame store; a later item must never attach the now-dangling
    // pointer. (Every live item died with the engine above.)
    EmoteItem::setSharedStore(nullptr);

    // 05-22 (POLH-02): the image provider lived with the engine; drop the
    // non-owning handle, then abort any in-flight isolated probe before the
    // settings store is synced. No probe completion may outlive the scene.
    emoteProvider_ = nullptr;
    if (proxyProbe_) {
        proxyProbe_->close();
    }

    // 04-01: if the engine never adopted the identity singleton (Main.qml
    // reaches it through the context property), delete it explicitly so the
    // process exits without a leaked credential holder. This runs AFTER the
    // tab sources stop (step 2) because each source holds raw auth captures
    // in its token/refresh callbacks; destroying auth first would leave those
    // callbacks pointing at a freed object during shutdown.

    // 2) then stop EVERY tab's source BEFORE the QSettings sync (Pitfall 6):
    //    stop() aborts in-flight QNAM replies, closes sockets with their
    //    signals detached, and sets the stopping flag each source's dtor
    //    asserts — the cache writes from this session flush below it.
    if (tabModel_) {
        // 05-08 (D5-21): quit writes the final ordered workspace before the
        // sources stop and QSettings syncs, so a change made just before
        // closing can never be lost. Smoke never owns the real workspace.
        if (!options_.smoke && appSettings_) {
            persistCurrentTabs("quit-final");
        }
        tabModel_->stopAll();
    }

    // 2.5) 05-20: release the mention audio service AFTER every source stopped
    //      (no in-flight frame can trigger a chime) and BEFORE the settings
    //      sync — the QSettings-backed store it persists into must outlive the
    //      audio service (T-05-50). Resetting here uninitializes miniaudio on
    //      the UI thread, deterministically, instead of at static teardown.
    mentionChime_.reset();

    // 2.6) only now is it safe to destroy the auth singleton: every source
    //      that could hold an auth callback has stopped above.
    auth::AuthController::destroyInstance();

    // 3) then QSettings sync — the one settings façade first (its accepted
    //    writes are already durable; this is the quit-time flush), then the
    //    ThemeController's legacy scope.
    if (appSettings_) {
        appSettings_->syncNow();
    }
    ThemeController::syncNow();
}

} // namespace whisper
