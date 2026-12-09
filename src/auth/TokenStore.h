#pragma once

// The one place a bearer token exists at rest.
//
// CARRIER: QSettings on this build is Windows NativeFormat — the registry
// scope HKCU\Software\Whisper\Whisper. main() sets only org/app names and
// nothing overrides the default format or storage path, so there is
// deliberately no .ini file anywhere. The constructor accepts an injected
// QSettings so a unit test can use its own test-only scope instead of the
// user's profile (the Phase 1 WR-03 rule).
//
// AT-REST PROTECTION: the token set is JSON, DPAPI-encrypted per user
// (CryptProtectData with CRYPTPROTECT_UI_FORBIDDEN), base64-encoded, and
// stored under `oauth/blob`. DPAPI protects against other Windows users,
// offline disk theft and casual inspection — it does NOT protect against a
// process running as the same user (that process can call
// CryptUnprotectData). This is a real improvement over plaintext, not a vault.
// Neither the plaintext nor the ciphertext is ever logged.

#include <QByteArray>
#include <QSettings>
#include <QString>

#include <optional>

class QSettings;

namespace whisper::auth {

// The DPAPI halves are free functions: pure Windows SDK calls, no state.
// Both return an empty QByteArray on failure and never log their input.
QByteArray protectForUser(const QByteArray &plain);
QByteArray unprotectForUser(const QByteArray &cipher);

struct TokenSet
{
    QString accessToken;
    QString refreshToken;
    qint64 expiresAtMs = 0;
    QString scope;
    qint64 userId = 0;
    QString name;
    QString avatar;
};

class TokenStore
{
public:
    // A null settings pointer resolves the app's own org/app scope (owning).
    // An injected pointer is NOT owned — the caller keeps it alive.
    explicit TokenStore(QSettings *settings = nullptr);
    virtual ~TokenStore();

    TokenStore(const TokenStore &) = delete;
    TokenStore &operator=(const TokenStore &) = delete;

    bool save(const TokenSet &tokens);
    // Any missing, corrupt, or undecryptable piece degrades to nullopt —
    // never a half-restored session.
    std::optional<TokenSet> load() const;
    void clear();

protected:
    // Test seams for deterministic backend-failure coverage. Production
    // delegates to the injected QSettings object.
    virtual void syncSettings() { settings_->sync(); }
    virtual QSettings::Status settingsStatus() const { return settings_->status(); }

private:
    QSettings *settings_;
    bool ownsSettings_;
};

} // namespace whisper::auth
