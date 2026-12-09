#pragma once

// The one typed QSettings façade for Phase 5 (POLH-02, D5-19/D5-20/D5-23).
//
// Every later settings surface — the Settings page sections, mention alerts,
// chat display and tab restore — reads and writes through this object instead
// of touching QSettings directly. That keeps one place responsible for:
//
//   * the namespaced key set (`settings/*`, `alert/*`, `chat/*`,
//     `moderation/*`, `tabs/*`, `debug/rawFrames`) and its D5-19 defaults;
//   * validation on read AND on commit (out-of-range or malformed values fall
//     back to the documented default / leave the last valid property intact —
//     never a silent clamp, never a crash);
//   * immediate durable writes: every accepted change is written and synced,
//     and a failed sync is reported instead of being claimed as a save;
//   * `settings/version` as the migration anchor (Phase 5 reads and writes 1;
//     an absent or unknown value is treated as 1 and never downgrades a
//     future version's stored number);
//   * the read-through migration of the legacy `rawFrames/enabled` key into
//     `debug/rawFrames`, leaving the legacy key in place for downgrades.
//
// CARRIER: QSettings on Windows is NativeFormat — the HKCU registry scope
// selected by main.cpp's profile setup. The constructor accepts an injected
// QSettings so tests use a temporary IniFormat scope instead of the user's
// real profile (the Phase 1 WR-03 rule). An injected pointer is NOT owned.

#include <QObject>
#include <QSettings>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include <optional>

namespace whisper {

// --- SOCKS5 proxy configuration (D5-20/D5-27) ------------------------------
//
// ProxyCandidate is the RAW input: its port is a signed int precisely so a
// stored or typed 65536 / -1 reaches validation intact instead of wrapping to
// a quint16. ProxyConfig is the NORMALIZED value and exists only after a
// successful validation; it is the ONE proxy type every consumer (Plan 09's
// controller, Plan 10's Network page) shares, so a second proxy struct must
// never appear elsewhere.
struct ProxyCandidate
{
    bool enabled = false;
    QString host;
    // Raw signed input. Never narrowed before validateProxyCandidate().
    int port = 0;
    QString username;
    // Plaintext lives only in memory and method arguments; persistence stores
    // base64(DPAPI) under proxy/passwordBlob.
    QString password;
};

struct ProxyConfig
{
    bool enabled = false;
    QString host;
    quint16 port = 0;
    QString username;
    QString password;
};

enum class ProxyValidationError
{
    None,
    // A non-empty host carrying a scheme, path, query, fragment, userinfo or
    // whitespace.
    InvalidHost,
    // Enabled with no host.
    MissingHost,
    // The raw signed port is outside 0..65535 (never wrapped first).
    PortOutOfRange,
    // Enabled with port 0.
    MissingPort,
};

struct ProxyValidationResult
{
    bool valid = false;
    ProxyValidationError error = ProxyValidationError::None;
    // Filled only when `valid`; the narrowed value callers may consume.
    std::optional<ProxyConfig> config;
};

class AppSettings : public QObject
{
    Q_OBJECT

    Q_PROPERTY(int settingsVersion READ settingsVersion CONSTANT)
    Q_PROPERTY(bool alertEnabled READ alertEnabled NOTIFY alertEnabledChanged)
    Q_PROPERTY(int alertVolume READ alertVolume NOTIFY alertVolumeChanged)
    Q_PROPERTY(QString customSoundPath READ customSoundPath NOTIFY customSoundPathChanged)
    Q_PROPERTY(int chatFontSize READ chatFontSize NOTIFY chatFontSizeChanged)
    Q_PROPERTY(bool showTimestamps READ showTimestamps NOTIFY showTimestampsChanged)
    Q_PROPERTY(double emoteScale READ emoteScale NOTIFY emoteScaleChanged)
    Q_PROPERTY(int defaultTimeoutMinutes READ defaultTimeoutMinutes
                   NOTIFY defaultTimeoutMinutesChanged)
    Q_PROPERTY(bool restoreTabsOnLaunch READ restoreTabsOnLaunch
                   NOTIFY restoreTabsOnLaunchChanged)
    Q_PROPERTY(bool rawFramesEnabled READ rawFramesEnabled NOTIFY rawFramesEnabledChanged)
    Q_PROPERTY(bool proxyEnabled READ proxyEnabled NOTIFY proxyEnabledChanged)
    Q_PROPERTY(QString proxyHost READ proxyHost NOTIFY proxyHostChanged)
    Q_PROPERTY(int proxyPort READ proxyPort NOTIFY proxyPortChanged)
    Q_PROPERTY(QString proxyUsername READ proxyUsername NOTIFY proxyUsernameChanged)
    Q_PROPERTY(bool proxySecretUnavailable READ proxySecretUnavailable
                   NOTIFY proxySecretUnavailableChanged)
    Q_PROPERTY(QString errorMessage READ errorMessage NOTIFY errorMessageChanged)

public:
    // A null settings pointer resolves the app's own org/app scope (owning).
    // An injected pointer is NOT owned — the caller keeps it alive.
    explicit AppSettings(QSettings *injected = nullptr);
    ~AppSettings() override;

    AppSettings(const AppSettings &) = delete;
    AppSettings &operator=(const AppSettings &) = delete;

    int settingsVersion() const { return 1; }
    bool alertEnabled() const { return alertEnabled_; }
    int alertVolume() const { return alertVolume_; }
    QString customSoundPath() const { return customSoundPath_; }
    int chatFontSize() const { return chatFontSize_; }
    bool showTimestamps() const { return showTimestamps_; }
    double emoteScale() const { return emoteScale_; }
    int defaultTimeoutMinutes() const { return defaultTimeoutMinutes_; }
    bool restoreTabsOnLaunch() const { return restoreTabsOnLaunch_; }
    bool rawFramesEnabled() const { return rawFramesEnabled_; }
    bool proxyEnabled() const { return proxyEnabled_; }
    QString proxyHost() const { return proxyHost_; }
    int proxyPort() const { return proxyPort_; }
    QString proxyUsername() const { return proxyUsername_; }
    // True only when a stored secret exists but cannot be opened here (a
    // different Windows user/machine, or a corrupted blob). Never a crash and
    // never a silent "password is empty" claim.
    bool proxySecretUnavailable() const { return proxySecretUnavailable_; }
    QString errorMessage() const { return errorMessage_; }

    // Every setter validates, writes immediately, syncs, and returns false
    // (leaving the property and the backend at their previous value) when the
    // backend refuses the write. A same-value call is a no-op that notifies
    // nothing.
    Q_INVOKABLE bool setAlertEnabled(bool enabled);
    Q_INVOKABLE bool setAlertVolume(int volume);
    Q_INVOKABLE bool setCustomSoundPath(const QString &path);
    // 05-05: clears the stored custom-sound selection. The key is removed
    // (not stored as an empty string) so "no custom sound" is the absent state
    // every reader already treats as the bundled default.
    Q_INVOKABLE bool clearCustomSoundPath();
    Q_INVOKABLE bool setChatFontSize(int pixels);
    Q_INVOKABLE bool setShowTimestamps(bool show);
    Q_INVOKABLE bool setEmoteScale(double scale);
    Q_INVOKABLE bool setDefaultTimeoutMinutes(int minutes);
    Q_INVOKABLE bool setRestoreTabsOnLaunch(bool restore);

    // Virtual so the QML harness can script setter/restoration failures
    // without forking production behaviour (Plan 07's rollback matrix).
    Q_INVOKABLE virtual bool setRawFramesEnabled(bool enabled);
    // Force-writes and syncs the supplied prior value even when the property
    // already equals it, so a failed/partial write can be genuinely rolled
    // back. Reports a failed sync and returns false without publishing.
    Q_INVOKABLE virtual bool restoreRawFramesEnabled(bool enabled);

    // Tab restore persistence (D5-21). The full ordered slug list replaces the
    // stored one; nothing is appended. Order and active selection are one
    // presence-aware transaction: a refused sync restores and verifies both
    // prior keys before the save error is published.
    Q_INVOKABLE bool saveTabs(const QStringList &open, const QString &active);
    Q_INVOKABLE QStringList openTabs() const;
    Q_INVOKABLE QString activeTab() const;

    // The proxy shape rules, in ONE place. Pure: no QSettings access, no sync,
    // no DPAPI work — so a controller can validate a candidate before probing
    // or persisting anything. `config` is filled only for a valid candidate,
    // and only then is the raw signed port narrowed to quint16.
    static ProxyValidationResult validateProxyCandidate(const ProxyCandidate &candidate);

    // The durable normalized value. The password is the decrypted secret, or
    // empty when none is stored / the blob cannot be opened here.
    ProxyConfig loadProxyConfig() const;
    // Revalidates (port widened back to int) before any write, writes every
    // field plus the blob and one sync, and publishes the in-memory state only
    // after the backend accepted all of it. An empty username clears proxy
    // authentication and drops the blob; a failed protection/sync returns
    // false and leaves the previous working configuration active.
    bool saveProxyConfig(const ProxyConfig &config);

    // The quit-time flush the application teardown performs after sources stop.
    Q_INVOKABLE bool syncNow();

    // The fixed inline-error vocabulary. The save message is public so a test
    // double can report exactly the production failure copy.
    static QString saveErrorMessage();
    static QString invalidValueErrorMessage();
    // Distinct from a refused save: the prior tab keys were restored in the
    // settings cache, but the rollback itself could not be verified durable.
    static QString tabRollbackSyncErrorMessage();

signals:
    void alertEnabledChanged(bool enabled);
    void alertVolumeChanged(int volume);
    void customSoundPathChanged(const QString &path);
    void chatFontSizeChanged(int pixels);
    void showTimestampsChanged(bool show);
    void emoteScaleChanged(double scale);
    void defaultTimeoutMinutesChanged(int minutes);
    void restoreTabsOnLaunchChanged(bool restore);
    void rawFramesEnabledChanged(bool enabled);
    void proxyEnabledChanged(bool enabled);
    void proxyHostChanged(const QString &host);
    void proxyPortChanged(int port);
    void proxyUsernameChanged(const QString &username);
    void proxySecretUnavailableChanged();
    void errorMessageChanged();

protected:
    // Test seams for deterministic backend-failure coverage, matching
    // TokenStore. Production delegates to the injected QSettings object.
    virtual void syncSettings();
    virtual QSettings::Status settingsStatus() const;

    // Sets the inline error (emitting only when it changes).
    void reportError(const QString &message);

private:
    // Writes + syncs one key. On failure the backend is restored to its
    // previous state (or the key removed when it did not exist) and the fixed
    // save error is reported.
    bool commitValue(const QString &key, const QVariant &value, const QVariant &previous);

    QSettings *settings_;
    bool ownsSettings_;

    bool alertEnabled_ = true;
    int alertVolume_ = 70;
    QString customSoundPath_;
    int chatFontSize_ = 14;
    bool showTimestamps_ = true;
    double emoteScale_ = 1.0;
    int defaultTimeoutMinutes_ = 10;
    bool restoreTabsOnLaunch_ = true;
    bool rawFramesEnabled_ = false;
    // The normalized proxy value currently active. Persisted fields are read
    // through validateProxyCandidate at construction, so these always describe
    // a configuration that passed the same rules a save must pass.
    bool proxyEnabled_ = false;
    QString proxyHost_;
    // Already narrowed: only a validated port ever lands here.
    int proxyPort_ = 0;
    QString proxyUsername_;
    QString proxyPassword_;
    bool proxySecretUnavailable_ = false;
    QString errorMessage_;
};

} // namespace whisper
