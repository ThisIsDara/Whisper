#pragma once

// The one owner of Whisper's global SOCKS5 policy (05-09, POLH-02 / D5-24
// through D5-27).
//
// Responsibilities:
//   * Validate a raw ProxyCandidate through AppSettings' pure validator before
//     any probe or persistence, so a 65536/-1 is rejected as itself and can
//     never be narrowed into a legal-looking zero.
//   * Probe a valid enabled candidate through an injected asynchronous
//     callback and commit only after a Reachable result. A failed candidate is
//     transactional: persisted settings, the active configuration, the global
//     proxy, every cache, and every tab stay exactly as they were.
//   * Apply exactly once through the single application-level proxy call site
//     in the .cpp, then request the cache-clear and reconnect-all callbacks.
//   * Collapse overlapping saves with a generation counter, so a stale probe
//     completion can never overwrite a newer save.
//
// Plan 10 supplies the real KickRest probe and Application's reconnect-all;
// Plan 16 supplies the cache-owner hooks. This controller knows none of them
// by type, only by callback.

#include "app/AppSettings.h"
#include "kick/ProxyProbeOutcome.h"

#include <QObject>
#include <QString>
#include <QVariantMap>

#include <functional>

namespace whisper {

// The single app-owned probe result, mapped from the neutral protocol outcome.
// Validation detail (the ProxyValidationError) travels beside it in the
// completion callback rather than adding a second result type.
struct ProxyProbeResult
{
    kick::ProxyProbeReason reason = kick::ProxyProbeReason::NetworkError;
    int httpStatus = 0;
};

class ProxyController : public QObject
{
    Q_OBJECT

public:
    // The injected asynchronous probe: receives the normalized config and
    // completes exactly once with the neutral-result mapping. Tests script it;
    // Plan 10/22 wire KickRest::probeProxy behind it.
    using ProbeCallback =
        std::function<void(const ProxyConfig &, std::function<void(ProxyProbeResult)>)>;
    using ClearCachesCallback = std::function<void()>;
    using ReconnectTabsCallback = std::function<void()>;
    // `validationError` is meaningful only for InvalidConfiguration; every
    // other completion passes None.
    using DoneCallback =
        std::function<void(ProxyProbeResult, ProxyValidationError)>;

    ProxyController(AppSettings *settings, ProbeCallback probe,
                    ClearCachesCallback clearCaches,
                    ReconnectTabsCallback reconnectTabs, QObject *parent = nullptr);
    ~ProxyController() override;

    ProxyController(const ProxyController &) = delete;
    ProxyController &operator=(const ProxyController &) = delete;

    // The C++ entry. Validates, probes enabled candidates, saves only after a
    // successful probe, applies the global proxy once, then clears caches and
    // reconnects tabs exactly once for a changed route. An unchanged config
    // completes after the probe without reconnecting.
    void saveAndApply(const ProxyCandidate &candidate, DoneCallback done);

    // QML-facing seams. QML passes the raw enabled/host/port/username/password
    // map plus a passwordIntent (preserve by default, replace, or clear) and
    // never constructs ProxyConfig. Preserve resolves the stored secret here,
    // before either probe or persistence; QML never receives it. The port must
    // be an integral signed integer; non-integral or out-of-int-range values
    // are rejected, never clamped or wrapped.
    Q_INVOKABLE void testConnection(const QVariantMap &input);
    Q_INVOKABLE void saveAndApply(const QVariantMap &input);

    // Applies the persisted configuration at startup without a probe and
    // without cache/reconnect callbacks (nothing has connected yet).
    void applyStartup();

    // The configuration currently known to be applied, for tests and for
    // diagnostics that never include the password.
    ProxyConfig activeConfig() const { return active_; }

    // Plan 10's adapter: the protocol outcome maps 1:1 into this app result.
    static ProxyProbeResult resultFromOutcome(const kick::ProxyProbeOutcome &outcome);

    // The fixed status/error vocabulary the QML surface renders. These strings
    // are stable: reachable, auth, refused, timeout, dns, unsupported, network,
    // invalid, save-failed, superseded, disabled.
    static QString reasonKey(kick::ProxyProbeReason reason);

signals:
    // Emitted once per QML-initiated call. `applied` is true only when the
    // requested route is now the active one (including an unchanged no-op and
    // the disabled NoProxy state); a probe/test failure is false.
    void operationFinished(const QString &reason, int httpStatus, bool applied);

private:
    ProxyCandidate candidateFromMap(const QVariantMap &input, bool *portOk) const;
    static bool configsEqual(const ProxyConfig &a, const ProxyConfig &b);
    static bool routesEqual(const ProxyConfig &a, const ProxyConfig &b);

    void applyToQt(const ProxyConfig &config);
    void complete(const DoneCallback &done, ProxyProbeResult result,
                  ProxyValidationError validationError);

    AppSettings *settings_;
    ProbeCallback probe_;
    ClearCachesCallback clearCaches_;
    ReconnectTabsCallback reconnectTabs_;

    ProxyConfig active_;
    bool activeKnown_ = false;
    // Monotonic per save request. A probe completion whose generation is not
    // the current one is stale and may not mutate anything.
    quint64 generation_ = 0;
};

} // namespace whisper
