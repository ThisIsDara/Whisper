#include "app/AppSettings.h"

#include "auth/SecretBlob.h"

#include <QByteArray>
#include <QHash>
#include <QVariant>

#include <cmath>

namespace whisper {

namespace {

// D5-20: the namespaced key set. These literals are the persistent contract
// shared by every later settings surface — never inline them elsewhere.
constexpr auto kVersionKey = "settings/version";
constexpr auto kAlertEnabledKey = "alert/enabled";
constexpr auto kAlertVolumeKey = "alert/volume";
constexpr auto kCustomSoundPathKey = "alert/customSoundPath";
constexpr auto kChatFontSizeKey = "chat/fontSize";
constexpr auto kShowTimestampsKey = "chat/showTimestamps";
constexpr auto kEmoteScaleKey = "chat/emoteScale";
constexpr auto kDefaultTimeoutKey = "moderation/defaultTimeoutMinutes";
constexpr auto kRestoreTabsKey = "tabs/restoreOnLaunch";
constexpr auto kTabsOpenKey = "tabs/open";
constexpr auto kTabsActiveKey = "tabs/active";
constexpr auto kRawFramesKey = "debug/rawFrames";
// D5-20/D5-27: the SOCKS5 group. `proxy/type` is recorded so a future
// non-SOCKS5 arm is a value, not a schema change; the password is stored only
// as base64(DPAPI) under proxy/passwordBlob.
constexpr auto kProxyEnabledKey = "proxy/enabled";
constexpr auto kProxyTypeKey = "proxy/type";
constexpr auto kProxyHostKey = "proxy/host";
constexpr auto kProxyPortKey = "proxy/port";
constexpr auto kProxyUsernameKey = "proxy/username";
constexpr auto kProxyBlobKey = "proxy/passwordBlob";
constexpr auto kProxyTypeSocks5 = "socks5";
// D5-19: the pre-Phase-5 flag. Read once for migration, never deleted.
constexpr auto kLegacyRawFramesKey = "rawFrames/enabled";

constexpr int kSettingsVersion = 1;

struct ReadOutcome
{
    bool invalid = false;
};

// Absent means "use the documented default" and is not an error; a present
// but unparsable or out-of-range value falls back to the default and marks the
// read invalid so construction can surface one inline error.
int readBoundedInt(QSettings &settings, const char *key, int fallback, int minimum,
                   int maximum, ReadOutcome &outcome)
{
    if (!settings.contains(QString::fromLatin1(key))) {
        return fallback;
    }
    bool ok = false;
    const int value = settings.value(QString::fromLatin1(key)).toInt(&ok);
    if (!ok || value < minimum || value > maximum) {
        outcome.invalid = true;
        return fallback;
    }
    return value;
}

double readBoundedDouble(QSettings &settings, const char *key, double fallback,
                         double minimum, double maximum, ReadOutcome &outcome)
{
    if (!settings.contains(QString::fromLatin1(key))) {
        return fallback;
    }
    bool ok = false;
    const double value = settings.value(QString::fromLatin1(key)).toDouble(&ok);
    if (!ok || !std::isfinite(value) || value < minimum || value > maximum) {
        outcome.invalid = true;
        return fallback;
    }
    return value;
}

bool readBool(QSettings &settings, const char *key, bool fallback, ReadOutcome &outcome)
{
    if (!settings.contains(QString::fromLatin1(key))) {
        return fallback;
    }
    const QVariant stored = settings.value(QString::fromLatin1(key));
    if (stored.typeId() == QMetaType::Bool) {
        return stored.toBool();
    }
    const QString text = stored.toString().trimmed().toLower();
    if (text == QStringLiteral("true") || text == QStringLiteral("1")) {
        return true;
    }
    if (text == QStringLiteral("false") || text == QStringLiteral("0")) {
        return false;
    }
    outcome.invalid = true;
    return fallback;
}

// A host is stored bare: no scheme, path, query, fragment, userinfo or
// whitespace. Emptiness is decided by the enabled/disabled rule, not here.
bool isWellFormedProxyHost(const QString &host)
{
    if (host.isEmpty()) {
        return true;
    }
    if (host.contains(QStringLiteral("://"))) {
        return false;
    }
    for (const QChar character : host) {
        if (character.isSpace() || character.category() == QChar::Other_Control) {
            return false;
        }
        if (character == QLatin1Char('/') || character == QLatin1Char('?')
            || character == QLatin1Char('#') || character == QLatin1Char('@')) {
            return false;
        }
    }
    return true;
}

// What the backend currently holds, before validation. The port stays a signed
// int on purpose: a stored 65536 must be refused AS 65536, never truncated to
// 0 and then accepted.
struct StoredProxy
{
    bool enabled = false;
    QString host;
    int rawPort = 0;
    QString username;
    QString password;
    bool secretUnavailable = false;
    bool invalid = false;
};

StoredProxy readStoredProxy(QSettings &settings, ReadOutcome &outcome)
{
    StoredProxy stored;
    stored.enabled = readBool(settings, kProxyEnabledKey, false, outcome);

    if (settings.contains(QString::fromLatin1(kProxyPortKey))) {
        bool ok = false;
        stored.rawPort = settings.value(QString::fromLatin1(kProxyPortKey)).toInt(&ok);
        if (!ok) {
            // Unparsable is out of range, not zero: validation refuses it.
            stored.rawPort = -1;
        }
    }
    stored.host = settings.value(QString::fromLatin1(kProxyHostKey)).toString();
    stored.username =
        settings.value(QString::fromLatin1(kProxyUsernameKey)).toString();

    // A blob only means something alongside a username (empty username is "no
    // auth"); opening one nobody would replay is a needless DPAPI call.
    if (!stored.username.isEmpty()) {
        const QString encoded =
            settings.value(QString::fromLatin1(kProxyBlobKey)).toString();
        if (!encoded.isEmpty()) {
            QString secret;
            if (auth::openForUser(encoded, &secret)) {
                stored.password = secret;
            } else {
                // Another user/machine or a corrupted blob: an explicit
                // unavailable secret, never a crash or a silent auth loop.
                stored.secretUnavailable = true;
            }
        }
    }

    ProxyCandidate candidate;
    candidate.enabled = stored.enabled;
    candidate.host = stored.host;
    candidate.port = stored.rawPort;
    candidate.username = stored.username;
    candidate.password = stored.password;

    const ProxyValidationResult validated = AppSettings::validateProxyCandidate(candidate);
    if (!validated.valid || !validated.config.has_value()) {
        // A read never mutates the schema: corrupt values fall back to the
        // documented disabled default and surface the inline error only.
        stored.enabled = false;
        stored.host.clear();
        stored.rawPort = 0;
        stored.username.clear();
        stored.password.clear();
        stored.secretUnavailable = false;
        stored.invalid = true;
        outcome.invalid = true;
        return stored;
    }

    stored.enabled = validated.config->enabled;
    stored.host = validated.config->host;
    stored.rawPort = int(validated.config->port);
    stored.username = validated.config->username;
    return stored;
}

} // namespace

AppSettings::AppSettings(QSettings *injected)
    : settings_(injected ? injected : new QSettings())
    , ownsSettings_(injected == nullptr)
{
    ReadOutcome outcome;

    // D5-20: settings/version is the future migration anchor. Phase 5 reads
    // and writes 1; an absent/malformed value is anchored to 1 immediately,
    // while a FUTURE stored version is left untouched (a downgrade must not
    // rewrite another release's schema number).
    bool anchorVersion = false;
    if (!settings_->contains(QString::fromLatin1(kVersionKey))) {
        anchorVersion = true;
    } else {
        bool ok = false;
        const int stored = settings_->value(QString::fromLatin1(kVersionKey)).toInt(&ok);
        anchorVersion = !ok || stored < kSettingsVersion;
    }
    if (anchorVersion) {
        settings_->setValue(QString::fromLatin1(kVersionKey), kSettingsVersion);
    }

    // D5-19 raw-frame migration: `debug/rawFrames` is canonical from Phase 5
    // on. When it is absent the legacy `rawFrames/enabled` value is adopted
    // and written forward; the legacy key is deliberately left in place so a
    // downgraded build still reads its own flag.
    bool migratedRawFrames = false;
    if (!settings_->contains(QString::fromLatin1(kRawFramesKey))
        && settings_->contains(QString::fromLatin1(kLegacyRawFramesKey))) {
        rawFramesEnabled_ =
            readBool(*settings_, kLegacyRawFramesKey, false, outcome);
        settings_->setValue(QString::fromLatin1(kRawFramesKey), rawFramesEnabled_);
        migratedRawFrames = true;
    } else {
        rawFramesEnabled_ = readBool(*settings_, kRawFramesKey, false, outcome);
    }

    alertEnabled_ = readBool(*settings_, kAlertEnabledKey, true, outcome);
    alertVolume_ = readBoundedInt(*settings_, kAlertVolumeKey, 70, 0, 100, outcome);
    customSoundPath_ =
        settings_->value(QString::fromLatin1(kCustomSoundPathKey)).toString();
    chatFontSize_ = readBoundedInt(*settings_, kChatFontSizeKey, 14, 10, 24, outcome);
    showTimestamps_ = readBool(*settings_, kShowTimestampsKey, true, outcome);
    emoteScale_ = readBoundedDouble(*settings_, kEmoteScaleKey, 1.0, 0.8, 1.5, outcome);
    defaultTimeoutMinutes_ =
        readBoundedInt(*settings_, kDefaultTimeoutKey, 10, 1, 10080, outcome);
    restoreTabsOnLaunch_ = readBool(*settings_, kRestoreTabsKey, true, outcome);

    // D5-27: the stored proxy is read through the same pure validator a save
    // must pass, so no constructor path can publish an out-of-range port or a
    // malformed host. A blob this account cannot open becomes an explicit
    // unavailable-secret state rather than a crash or a silent empty password.
    const StoredProxy storedProxy = readStoredProxy(*settings_, outcome);
    proxyEnabled_ = storedProxy.enabled;
    proxyHost_ = storedProxy.host;
    proxyPort_ = storedProxy.rawPort;
    proxyUsername_ = storedProxy.username;
    proxyPassword_ = storedProxy.password;
    proxySecretUnavailable_ = storedProxy.secretUnavailable;

    // The two construction writes (version anchor, raw-frame migration) are
    // durable state, so they are synced like any other accepted change.
    if (anchorVersion || migratedRawFrames) {
        syncSettings();
        if (settingsStatus() != QSettings::NoError) {
            reportError(saveErrorMessage());
        }
    }

    if (outcome.invalid) {
        errorMessage_ = invalidValueErrorMessage();
    }
}

AppSettings::~AppSettings()
{
    if (ownsSettings_) {
        delete settings_;
    }
}

QString AppSettings::saveErrorMessage()
{
    return QStringLiteral("Settings could not be saved.");
}

QString AppSettings::invalidValueErrorMessage()
{
    return QStringLiteral("Value out of range.");
}

QString AppSettings::tabRollbackSyncErrorMessage()
{
    return QStringLiteral("Previous tabs could not be verified after a save failure.");
}

void AppSettings::syncSettings()
{
    settings_->sync();
}

QSettings::Status AppSettings::settingsStatus() const
{
    return settings_->status();
}

void AppSettings::reportError(const QString &message)
{
    if (errorMessage_ == message) {
        return;
    }
    errorMessage_ = message;
    Q_EMIT errorMessageChanged();
}

bool AppSettings::commitValue(const QString &key, const QVariant &value,
                              const QVariant &previous)
{
    const bool hadKey = settings_->contains(key);
    settings_->setValue(key, value);
    syncSettings();
    if (settingsStatus() != QSettings::NoError) {
        // The write is only a save when the backend committed it. Restore the
        // previous state so the store never disagrees with the reported value.
        if (hadKey) {
            settings_->setValue(key, previous);
        } else {
            settings_->remove(key);
        }
        reportError(saveErrorMessage());
        return false;
    }
    if (!errorMessage_.isEmpty()) {
        errorMessage_.clear();
        Q_EMIT errorMessageChanged();
    }
    return true;
}

bool AppSettings::setAlertEnabled(bool enabled)
{
    if (enabled == alertEnabled_) {
        return true;
    }
    if (!commitValue(QString::fromLatin1(kAlertEnabledKey), enabled, alertEnabled_)) {
        return false;
    }
    alertEnabled_ = enabled;
    Q_EMIT alertEnabledChanged(alertEnabled_);
    return true;
}

bool AppSettings::setAlertVolume(int volume)
{
    if (volume < 0 || volume > 100) {
        reportError(invalidValueErrorMessage());
        return false;
    }
    if (volume == alertVolume_) {
        return true;
    }
    if (!commitValue(QString::fromLatin1(kAlertVolumeKey), volume, alertVolume_)) {
        return false;
    }
    alertVolume_ = volume;
    Q_EMIT alertVolumeChanged(alertVolume_);
    return true;
}

bool AppSettings::setCustomSoundPath(const QString &path)
{
    const QString normalized = path.trimmed();
    if (normalized == customSoundPath_) {
        return true;
    }
    if (!commitValue(QString::fromLatin1(kCustomSoundPathKey), normalized,
                     customSoundPath_)) {
        return false;
    }
    customSoundPath_ = normalized;
    Q_EMIT customSoundPathChanged(customSoundPath_);
    return true;
}

bool AppSettings::clearCustomSoundPath()
{
    if (customSoundPath_.isEmpty()) {
        return true;
    }
    const QString previous = customSoundPath_;
    const bool hadKey = settings_->contains(QString::fromLatin1(kCustomSoundPathKey));
    // Absent is the "no custom sound" state; an empty stored string would be
    // indistinguishable from a broken value to every reader.
    settings_->remove(QString::fromLatin1(kCustomSoundPathKey));
    syncSettings();
    if (settingsStatus() != QSettings::NoError) {
        if (hadKey) {
            settings_->setValue(QString::fromLatin1(kCustomSoundPathKey), previous);
            // Cached restoration is not durability proof: sync the rollback
            // and distinguish an unverifiable recovery from a refused save,
            // exactly as saveTabs does.
            syncSettings();
        }
        reportError(hadKey && settingsStatus() != QSettings::NoError
                        ? QStringLiteral("Previous sound setting could not be "
                                         "verified after a save failure.")
                        : saveErrorMessage());
        return false;
    }
    customSoundPath_.clear();
    Q_EMIT customSoundPathChanged(customSoundPath_);
    if (!errorMessage_.isEmpty()) {
        errorMessage_.clear();
        Q_EMIT errorMessageChanged();
    }
    return true;
}

bool AppSettings::setChatFontSize(int pixels)
{
    if (pixels < 10 || pixels > 24) {
        reportError(invalidValueErrorMessage());
        return false;
    }
    if (pixels == chatFontSize_) {
        return true;
    }
    if (!commitValue(QString::fromLatin1(kChatFontSizeKey), pixels, chatFontSize_)) {
        return false;
    }
    chatFontSize_ = pixels;
    Q_EMIT chatFontSizeChanged(chatFontSize_);
    return true;
}

bool AppSettings::setShowTimestamps(bool show)
{
    if (show == showTimestamps_) {
        return true;
    }
    if (!commitValue(QString::fromLatin1(kShowTimestampsKey), show, showTimestamps_)) {
        return false;
    }
    showTimestamps_ = show;
    Q_EMIT showTimestampsChanged(showTimestamps_);
    return true;
}

bool AppSettings::setEmoteScale(double scale)
{
    if (!std::isfinite(scale) || scale < 0.8 || scale > 1.5) {
        reportError(invalidValueErrorMessage());
        return false;
    }
    if (qFuzzyCompare(scale, emoteScale_)) {
        return true;
    }
    if (!commitValue(QString::fromLatin1(kEmoteScaleKey), scale, emoteScale_)) {
        return false;
    }
    emoteScale_ = scale;
    Q_EMIT emoteScaleChanged(emoteScale_);
    return true;
}

bool AppSettings::setDefaultTimeoutMinutes(int minutes)
{
    if (minutes < 1 || minutes > 10080) {
        reportError(invalidValueErrorMessage());
        return false;
    }
    if (minutes == defaultTimeoutMinutes_) {
        return true;
    }
    if (!commitValue(QString::fromLatin1(kDefaultTimeoutKey), minutes,
                     defaultTimeoutMinutes_)) {
        return false;
    }
    defaultTimeoutMinutes_ = minutes;
    Q_EMIT defaultTimeoutMinutesChanged(defaultTimeoutMinutes_);
    return true;
}

bool AppSettings::setRestoreTabsOnLaunch(bool restore)
{
    if (restore == restoreTabsOnLaunch_) {
        return true;
    }
    if (!commitValue(QString::fromLatin1(kRestoreTabsKey), restore,
                     restoreTabsOnLaunch_)) {
        return false;
    }
    restoreTabsOnLaunch_ = restore;
    Q_EMIT restoreTabsOnLaunchChanged(restoreTabsOnLaunch_);
    return true;
}

bool AppSettings::setRawFramesEnabled(bool enabled)
{
    if (enabled == rawFramesEnabled_) {
        return true;
    }
    if (!commitValue(QString::fromLatin1(kRawFramesKey), enabled, rawFramesEnabled_)) {
        return false;
    }
    rawFramesEnabled_ = enabled;
    Q_EMIT rawFramesEnabledChanged(rawFramesEnabled_);
    return true;
}

bool AppSettings::restoreRawFramesEnabled(bool enabled)
{
    // Deliberately no same-value short circuit: the caller is restoring a
    // prior value after a partial/failed transaction, so the write itself is
    // the proof. It is synced before the property is published.
    const bool hadKey = settings_->contains(QString::fromLatin1(kRawFramesKey));
    settings_->setValue(QString::fromLatin1(kRawFramesKey), enabled);
    syncSettings();
    if (settingsStatus() != QSettings::NoError) {
        if (hadKey) {
            settings_->setValue(QString::fromLatin1(kRawFramesKey), rawFramesEnabled_);
        } else {
            settings_->remove(QString::fromLatin1(kRawFramesKey));
        }
        reportError(saveErrorMessage());
        return false;
    }
    if (rawFramesEnabled_ != enabled) {
        rawFramesEnabled_ = enabled;
        Q_EMIT rawFramesEnabledChanged(rawFramesEnabled_);
    }
    if (!errorMessage_.isEmpty()) {
        errorMessage_.clear();
        Q_EMIT errorMessageChanged();
    }
    return true;
}

bool AppSettings::saveTabs(const QStringList &open, const QString &active)
{
    const QString openKey = QString::fromLatin1(kTabsOpenKey);
    const QString activeKey = QString::fromLatin1(kTabsActiveKey);
    const bool hadOpen = settings_->contains(openKey);
    const bool hadActive = settings_->contains(activeKey);
    const QVariant previousOpen = settings_->value(openKey);
    const QVariant previousActive = settings_->value(activeKey);

    settings_->setValue(openKey, open);
    settings_->setValue(activeKey, active);
    syncSettings();
    if (settingsStatus() != QSettings::NoError) {
        // A failed sync can leave order and selection split across the two
        // keys. Restore exact value AND presence for both before reporting the
        // refusal; an absent key must not become a present empty value.
        if (hadOpen) {
            settings_->setValue(openKey, previousOpen);
        } else {
            settings_->remove(openKey);
        }
        if (hadActive) {
            settings_->setValue(activeKey, previousActive);
        } else {
            settings_->remove(activeKey);
        }

        // Cached restoration is not durability proof. Sync the rollback and
        // distinguish an unverifiable recovery from an ordinary refused save.
        syncSettings();
        reportError(settingsStatus() != QSettings::NoError
                        ? tabRollbackSyncErrorMessage()
                        : saveErrorMessage());
        return false;
    }
    if (!errorMessage_.isEmpty()) {
        errorMessage_.clear();
        Q_EMIT errorMessageChanged();
    }
    return true;
}

QStringList AppSettings::openTabs() const
{
    QStringList result;
    const QStringList stored =
        settings_->value(QString::fromLatin1(kTabsOpenKey)).toStringList();
    result.reserve(stored.size());
    for (const QString &slug : stored) {
        if (!slug.isEmpty()) {
            result.append(slug);
        }
    }
    return result;
}

QString AppSettings::activeTab() const
{
    return settings_->value(QString::fromLatin1(kTabsActiveKey)).toString();
}

ProxyValidationResult AppSettings::validateProxyCandidate(const ProxyCandidate &candidate)
{
    ProxyValidationResult result;

    // The raw signed port is judged before anything narrows it: a 65536 is
    // refused as 65536, never first wrapped into a legal-looking zero.
    if (candidate.port < 0 || candidate.port > 65535) {
        result.error = ProxyValidationError::PortOutOfRange;
        return result;
    }
    if (!isWellFormedProxyHost(candidate.host)) {
        result.error = ProxyValidationError::InvalidHost;
        return result;
    }
    if (candidate.enabled) {
        if (candidate.host.isEmpty()) {
            result.error = ProxyValidationError::MissingHost;
            return result;
        }
        if (candidate.port < 1) {
            result.error = ProxyValidationError::MissingPort;
            return result;
        }
    }

    // Only a candidate that passed every rule is narrowed.
    ProxyConfig config;
    config.enabled = candidate.enabled;
    config.host = candidate.host;
    config.port = static_cast<quint16>(candidate.port);
    config.username = candidate.username;
    config.password = candidate.password;

    result.valid = true;
    result.error = ProxyValidationError::None;
    result.config = config;
    return result;
}

ProxyConfig AppSettings::loadProxyConfig() const
{
    ProxyConfig config;
    config.enabled = proxyEnabled_;
    config.host = proxyHost_;
    // proxyPort_ only ever holds a value the validator produced.
    config.port = static_cast<quint16>(proxyPort_);
    config.username = proxyUsername_;
    config.password = proxyPassword_;
    return config;
}

bool AppSettings::saveProxyConfig(const ProxyConfig &config)
{
    ProxyCandidate candidate;
    candidate.enabled = config.enabled;
    candidate.host = config.host;
    // Widen the normalized port back to the raw signed field so the SAME pure
    // validator owns the rules; no caller can bypass them by pre-narrowing.
    candidate.port = int(config.port);
    candidate.username = config.username;
    candidate.password = config.password;

    const ProxyValidationResult validated = validateProxyCandidate(candidate);
    if (!validated.valid || !validated.config.has_value()) {
        reportError(invalidValueErrorMessage());
        return false;
    }
    const ProxyConfig normalized = *validated.config;

    // Empty username means "no auth": the secret is dropped with it rather
    // than persisting a blob nothing would ever replay.
    const bool keepSecret =
        !normalized.username.isEmpty() && !normalized.password.isEmpty();
    QString encodedBlob;
    if (keepSecret) {
        encodedBlob = auth::sealForUser(normalized.password);
        if (encodedBlob.isEmpty()) {
            // Protection failed: report honestly and leave the previous
            // configuration untouched.
            reportError(saveErrorMessage());
            return false;
        }
    }

    const QString enabledKey = QString::fromLatin1(kProxyEnabledKey);
    const QString typeKey = QString::fromLatin1(kProxyTypeKey);
    const QString hostKey = QString::fromLatin1(kProxyHostKey);
    const QString portKey = QString::fromLatin1(kProxyPortKey);
    const QString usernameKey = QString::fromLatin1(kProxyUsernameKey);
    const QString blobKey = QString::fromLatin1(kProxyBlobKey);
    const QStringList keys{enabledKey, typeKey, hostKey, portKey, usernameKey, blobKey};

    // Snapshot the whole group so a refused sync restores the last working
    // configuration instead of leaving a half-written one behind.
    QHash<QString, QVariant> previous;
    QStringList present;
    for (const QString &key : keys) {
        if (settings_->contains(key)) {
            present.append(key);
            previous.insert(key, settings_->value(key));
        }
    }

    settings_->setValue(enabledKey, normalized.enabled);
    settings_->setValue(typeKey, QString::fromLatin1(kProxyTypeSocks5));
    settings_->setValue(hostKey, normalized.host);
    settings_->setValue(portKey, int(normalized.port));
    settings_->setValue(usernameKey, normalized.username);
    if (keepSecret) {
        settings_->setValue(blobKey, encodedBlob);
    } else {
        settings_->remove(blobKey);
    }

    syncSettings();
    if (settingsStatus() != QSettings::NoError) {
        for (const QString &key : keys) {
            if (present.contains(key)) {
                settings_->setValue(key, previous.value(key));
            } else {
                settings_->remove(key);
            }
        }
        reportError(saveErrorMessage());
        return false;
    }

    // All writes plus the sync succeeded: only now is the new value published.
    const bool enabledChanged = proxyEnabled_ != normalized.enabled;
    const bool hostChanged = proxyHost_ != normalized.host;
    const bool portChanged = proxyPort_ != int(normalized.port);
    const bool usernameChanged = proxyUsername_ != normalized.username;
    const bool unavailableChanged = proxySecretUnavailable_;

    proxyEnabled_ = normalized.enabled;
    proxyHost_ = normalized.host;
    proxyPort_ = int(normalized.port);
    proxyUsername_ = normalized.username;
    proxyPassword_ = keepSecret ? normalized.password : QString();
    proxySecretUnavailable_ = false;

    if (enabledChanged) {
        Q_EMIT proxyEnabledChanged(proxyEnabled_);
    }
    if (hostChanged) {
        Q_EMIT proxyHostChanged(proxyHost_);
    }
    if (portChanged) {
        Q_EMIT proxyPortChanged(proxyPort_);
    }
    if (usernameChanged) {
        Q_EMIT proxyUsernameChanged(proxyUsername_);
    }
    if (unavailableChanged) {
        Q_EMIT proxySecretUnavailableChanged();
    }
    if (!errorMessage_.isEmpty()) {
        errorMessage_.clear();
        Q_EMIT errorMessageChanged();
    }
    return true;
}

bool AppSettings::syncNow()
{
    syncSettings();
    if (settingsStatus() != QSettings::NoError) {
        reportError(saveErrorMessage());
        return false;
    }
    return true;
}

} // namespace whisper
