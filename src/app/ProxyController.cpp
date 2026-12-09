#include "app/ProxyController.h"

#include <QMetaType>
#include <QNetworkProxy>
#include <QPointer>
#include <QVariant>

#include <cmath>
#include <limits>
#include <utility>

namespace whisper {

namespace {

// The QML map keys, in one place. No credential is ever echoed in an error,
// a log line, or a signal payload.
constexpr auto kEnabledKey = "enabled";
constexpr auto kHostKey = "host";
constexpr auto kPortKey = "port";
constexpr auto kUsernameKey = "username";
constexpr auto kPasswordKey = "password";
constexpr auto kPasswordIntentKey = "passwordIntent";

} // namespace

ProxyController::ProxyController(AppSettings *settings, ProbeCallback probe,
                                 ClearCachesCallback clearCaches,
                                 ReconnectTabsCallback reconnectTabs,
                                 QObject *parent)
    : QObject(parent)
    , settings_(settings)
    , probe_(std::move(probe))
    , clearCaches_(std::move(clearCaches))
    , reconnectTabs_(std::move(reconnectTabs))
{
    Q_ASSERT(settings_ != nullptr);
}

ProxyController::~ProxyController() = default;

ProxyProbeResult ProxyController::resultFromOutcome(const kick::ProxyProbeOutcome &outcome)
{
    ProxyProbeResult result;
    result.reason = outcome.reason;
    result.httpStatus = outcome.httpStatus;
    return result;
}

QString ProxyController::reasonKey(kick::ProxyProbeReason reason)
{
    switch (reason) {
    case kick::ProxyProbeReason::Reachable:
        return QStringLiteral("reachable");
    case kick::ProxyProbeReason::AuthFailure:
        return QStringLiteral("auth");
    case kick::ProxyProbeReason::Refused:
        return QStringLiteral("refused");
    case kick::ProxyProbeReason::Timeout:
        return QStringLiteral("timeout");
    case kick::ProxyProbeReason::HostNotFound:
        return QStringLiteral("dns");
    case kick::ProxyProbeReason::Unsupported:
        return QStringLiteral("unsupported");
    case kick::ProxyProbeReason::NetworkError:
        return QStringLiteral("network");
    case kick::ProxyProbeReason::InvalidConfiguration:
        return QStringLiteral("invalid");
    case kick::ProxyProbeReason::SaveFailed:
        return QStringLiteral("save-failed");
    case kick::ProxyProbeReason::Superseded:
        return QStringLiteral("superseded");
    case kick::ProxyProbeReason::Disabled:
        return QStringLiteral("disabled");
    }
    return QStringLiteral("network");
}

bool ProxyController::configsEqual(const ProxyConfig &a, const ProxyConfig &b)
{
    return a.enabled == b.enabled && a.host == b.host && a.port == b.port
           && a.username == b.username && a.password == b.password;
}

bool ProxyController::routesEqual(const ProxyConfig &a, const ProxyConfig &b)
{
    // While disabled the route is NoProxy regardless of the retained host or
    // port, so editing those fields while off persists them without forcing a
    // pointless reconnect.
    if (!a.enabled || !b.enabled) {
        return a.enabled == b.enabled;
    }
    return a.host == b.host && a.port == b.port && a.username == b.username
           && a.password == b.password;
}

void ProxyController::applyToQt(const ProxyConfig &config)
{
    // The ONE application-level proxy call site (D5-24). Every HTTP owner and
    // every websocket inherits it; no per-owner setProxy exists anywhere.
    //
    // The off state is an explicit NoProxy, not "whatever the system uses":
    // setting the application proxy permanently disables Qt's system-proxy
    // detection, and this app never enabled it. Turning the proxy off returns
    // Whisper to direct connections without claiming system detection was
    // restored.
    QNetworkProxy proxy(QNetworkProxy::NoProxy);
    if (config.enabled) {
        // THE proxy properties require a normalized quint16 port, which only
        // validation produces. Socks5Proxy's default capabilities include
        // HostNameLookupCapability, so host names resolve through the proxy
        // (SOCKS5h behaviour) without a separate mode.
        proxy = QNetworkProxy(QNetworkProxy::Socks5Proxy, config.host, config.port);
        if (!config.username.isEmpty()) {
            proxy.setUser(config.username);
            proxy.setPassword(config.password);
        }
    }
    QNetworkProxy::setApplicationProxy(proxy);
}

void ProxyController::complete(const DoneCallback &done, ProxyProbeResult result,
                               ProxyValidationError validationError)
{
    if (done) {
        done(result, validationError);
    }
}

ProxyCandidate ProxyController::candidateFromMap(const QVariantMap &input, bool *portOk) const
{
    ProxyCandidate candidate;
    candidate.enabled = input.value(QString::fromLatin1(kEnabledKey)).toBool();
    candidate.host = input.value(QString::fromLatin1(kHostKey)).toString();
    candidate.username = input.value(QString::fromLatin1(kUsernameKey)).toString();

    // WR-04: an empty QML field is not a clear request. Resolve intent in C++
    // before validation so Test connection and Save probe the same effective
    // credential. Unknown/missing intent defaults to preserve, never erasure.
    const QString passwordIntent =
        input.value(QString::fromLatin1(kPasswordIntentKey)).toString();
    if (passwordIntent == QStringLiteral("replace")) {
        candidate.password = input.value(QString::fromLatin1(kPasswordKey)).toString();
    } else if (passwordIntent == QStringLiteral("clear")) {
        candidate.password.clear();
    } else {
        candidate.password = settings_->loadProxyConfig().password;
    }

    // Empty username means no authentication. Apply that rule AFTER intent
    // resolution so even a preserved or replacement secret cannot reach the
    // probe or the saved config without a username.
    if (candidate.username.isEmpty()) {
        candidate.password.clear();
    }

    *portOk = true;
    const QVariant rawPort = input.value(QString::fromLatin1(kPortKey));
    if (!rawPort.isValid()) {
        // An absent port is the disabled default; an enabled candidate is then
        // rejected by MissingPort, never silently assigned a port.
        candidate.port = 0;
        return candidate;
    }

    const int typeId = rawPort.typeId();
    if (typeId == QMetaType::Double || typeId == QMetaType::Float) {
        // QML numbers arrive as Double. Require an integral, finite value that
        // fits a signed int before narrowing; 1080.5 and 1e100 are rejected.
        bool ok = false;
        const double value = rawPort.toDouble(&ok);
        if (!ok || !std::isfinite(value) || std::trunc(value) != value
            || value < double(std::numeric_limits<int>::min())
            || value > double(std::numeric_limits<int>::max())) {
            *portOk = false;
            candidate.port = -1;
            return candidate;
        }
        candidate.port = int(value);
        return candidate;
    }

    if (typeId == QMetaType::Int || typeId == QMetaType::LongLong
        || typeId == QMetaType::Short || typeId == QMetaType::SChar
        || typeId == QMetaType::UInt || typeId == QMetaType::ULongLong
        || typeId == QMetaType::UShort || typeId == QMetaType::UChar) {
        bool ok = false;
        const qlonglong value = rawPort.toLongLong(&ok);
        if (!ok || value < qlonglong(std::numeric_limits<int>::min())
            || value > qlonglong(std::numeric_limits<int>::max())) {
            *portOk = false;
            candidate.port = -1;
            return candidate;
        }
        candidate.port = int(value);
        return candidate;
    }

    // Strings and every other type are not an integral signed integer.
    *portOk = false;
    candidate.port = -1;
    return candidate;
}

void ProxyController::saveAndApply(const ProxyCandidate &candidate, DoneCallback done)
{
    // Every new save request supersedes any in-flight probe, including one
    // that is about to complete on the same stack.
    const quint64 generation = ++generation_;

    if (settings_ == nullptr) {
        complete(done, {kick::ProxyProbeReason::SaveFailed, 0},
                 ProxyValidationError::None);
        return;
    }

    // The pure validator is the only rule owner. Invalid input completes with
    // the typed error before any probe, save, apply, cache clear, or reconnect.
    const ProxyValidationResult validated =
        AppSettings::validateProxyCandidate(candidate);
    if (!validated.valid || !validated.config.has_value()) {
        complete(done, {kick::ProxyProbeReason::InvalidConfiguration, 0},
                 validated.error);
        return;
    }

    // Only a validated result narrows the raw signed port to quint16.
    const ProxyConfig config = *validated.config;

    if (!config.enabled) {
        // Disabled skips probing entirely. Persist first; apply only when the
        // route actually changes (enabled -> off, or first knowledge), then
        // request the documented flush/reconnect once.
        const bool fullSame = activeKnown_ && configsEqual(active_, config);
        if (!fullSame && !settings_->saveProxyConfig(config)) {
            complete(done, {kick::ProxyProbeReason::SaveFailed, 0},
                     ProxyValidationError::None);
            return;
        }
        const bool routeChanged = !activeKnown_ || !routesEqual(active_, config);
        if (routeChanged) {
            applyToQt(config);
            active_ = config;
            activeKnown_ = true;
            if (clearCaches_) {
                clearCaches_();
            }
            if (reconnectTabs_) {
                reconnectTabs_();
            }
        } else {
            active_ = config;
            activeKnown_ = true;
        }
        complete(done, {kick::ProxyProbeReason::Disabled, 0},
                 ProxyValidationError::None);
        return;
    }

    if (!probe_) {
        complete(done, {kick::ProxyProbeReason::Unsupported, 0},
                 ProxyValidationError::None);
        return;
    }

    const QPointer<ProxyController> guard(this);
    probe_(config, [this, guard, generation, config, done](ProxyProbeResult result) {
        // The probe outlives this controller only on an abnormal teardown; a
        // dangling this would be undefined. The guard makes that a no-op.
        if (!guard) {
            return;
        }
        // A newer save started while this probe was in flight: it may not
        // touch the persisted value, the active route, or the callbacks.
        if (generation != generation_) {
            complete(done, {kick::ProxyProbeReason::Superseded, 0},
                     ProxyValidationError::None);
            return;
        }

        if (result.reason != kick::ProxyProbeReason::Reachable) {
            // Failed probe: no save, no apply, no cache clear, no reconnect.
            // The previous persisted and active configuration stay untouched.
            complete(done, result, ProxyValidationError::None);
            return;
        }

        const bool fullSame = activeKnown_ && configsEqual(active_, config);
        if (fullSame) {
            // Unchanged and already active: the probe proved it still works,
            // and nothing needs reconnecting.
            complete(done, result, ProxyValidationError::None);
            return;
        }

        // Commit durably before mutating the live route. A refused save leaves
        // both the persisted and the active configuration unchanged.
        if (!settings_->saveProxyConfig(config)) {
            complete(done, {kick::ProxyProbeReason::SaveFailed, 0},
                     ProxyValidationError::None);
            return;
        }

        const bool routeChanged = !activeKnown_ || !routesEqual(active_, config);
        active_ = config;
        activeKnown_ = true;
        if (routeChanged) {
            applyToQt(config);
            if (clearCaches_) {
                clearCaches_();
            }
            if (reconnectTabs_) {
                reconnectTabs_();
            }
        }
        complete(done, result, ProxyValidationError::None);
    });
}

void ProxyController::testConnection(const QVariantMap &input)
{
    bool portOk = false;
    const ProxyCandidate candidate = candidateFromMap(input, &portOk);
    if (!portOk) {
        Q_EMIT operationFinished(reasonKey(kick::ProxyProbeReason::InvalidConfiguration),
                                 0, false);
        return;
    }

    const ProxyValidationResult validated =
        AppSettings::validateProxyCandidate(candidate);
    if (!validated.valid || !validated.config.has_value()) {
        Q_EMIT operationFinished(reasonKey(kick::ProxyProbeReason::InvalidConfiguration),
                                 0, false);
        return;
    }

    const ProxyConfig config = *validated.config;
    if (!config.enabled) {
        // Off is a truthful "disabled" result, never a fabricated Reachable.
        Q_EMIT operationFinished(reasonKey(kick::ProxyProbeReason::Disabled), 0, false);
        return;
    }

    if (!probe_) {
        Q_EMIT operationFinished(reasonKey(kick::ProxyProbeReason::Unsupported), 0, false);
        return;
    }

    // Test connection never saves, applies, clears caches, or reconnects, and
    // it does not advance the save generation (a running save must not be
    // cancelled by testing another candidate).
    const QPointer<ProxyController> guard(this);
    probe_(config, [this, guard](ProxyProbeResult result) {
        if (!guard) {
            return;
        }
        Q_EMIT operationFinished(reasonKey(result.reason), result.httpStatus, false);
    });
}

void ProxyController::saveAndApply(const QVariantMap &input)
{
    bool portOk = false;
    const ProxyCandidate candidate = candidateFromMap(input, &portOk);
    if (!portOk) {
        Q_EMIT operationFinished(reasonKey(kick::ProxyProbeReason::InvalidConfiguration),
                                 0, false);
        return;
    }

    saveAndApply(candidate,
                 [this](ProxyProbeResult result, ProxyValidationError) {
                     const bool applied =
                         result.reason == kick::ProxyProbeReason::Reachable
                         || result.reason == kick::ProxyProbeReason::Disabled;
                     Q_EMIT operationFinished(reasonKey(result.reason),
                                              result.httpStatus, applied);
                 });
}

void ProxyController::applyStartup()
{
    if (settings_ == nullptr) {
        return;
    }
    // Startup applies the durable value before the first network request and
    // performs no probe: there is no live route to protect yet.
    ++generation_;
    active_ = settings_->loadProxyConfig();
    activeKnown_ = true;
    applyToQt(active_);
}

} // namespace whisper
