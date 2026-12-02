#include "auth/TokenStore.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QSettings>

#ifdef Q_OS_WIN
#include <windows.h>
// CryptProtectData / CryptUnprotectData — link crypt32 (Windows SDK).
#include <dpapi.h>
#endif

namespace whisper::auth {

namespace {

constexpr auto kBlobKey = "oauth/blob";
constexpr auto kExpiresAtKey = "oauth/expiresAtMs";
constexpr auto kScopeKey = "oauth/scope";
constexpr auto kUserIdKey = "oauth/userId";
constexpr auto kNameKey = "oauth/name";
constexpr auto kAvatarKey = "oauth/avatar";

qint64 readInt64(const QJsonObject &object, const QString &key)
{
    const QJsonValue value = object.value(key);
    if (value.isDouble()) {
        return static_cast<qint64>(value.toDouble());
    }
    if (value.isString()) {
        bool ok = false;
        const qint64 parsed = value.toString().toLongLong(&ok);
        return ok ? parsed : 0;
    }
    return 0;
}

} // namespace

#ifdef Q_OS_WIN
QByteArray protectForUser(const QByteArray &plain)
{
    if (plain.isEmpty()) {
        return {};
    }
    DATA_BLOB in{static_cast<DWORD>(plain.size()),
                 reinterpret_cast<BYTE *>(const_cast<char *>(plain.constData()))};
    DATA_BLOB out{};
    if (!CryptProtectData(&in, L"Whisper", nullptr, nullptr, nullptr,
                          CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        return {};
    }
    const QByteArray cipher(reinterpret_cast<const char *>(out.pbData), int(out.cbData));
    LocalFree(out.pbData);
    return cipher;
}

QByteArray unprotectForUser(const QByteArray &cipher)
{
    if (cipher.isEmpty()) {
        return {};
    }
    DATA_BLOB in{static_cast<DWORD>(cipher.size()),
                 reinterpret_cast<BYTE *>(const_cast<char *>(cipher.constData()))};
    DATA_BLOB out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr,
                            CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        return {};
    }
    const QByteArray plain(reinterpret_cast<const char *>(out.pbData), int(out.cbData));
    LocalFree(out.pbData);
    return plain;
}
#else
// The project is Windows-first (PROJECT.md); other platforms degrade to the
// honest signed-out state rather than storing a token in the clear.
QByteArray protectForUser(const QByteArray &)
{
    return {};
}

QByteArray unprotectForUser(const QByteArray &)
{
    return {};
}
#endif

TokenStore::TokenStore(QSettings *settings)
    : settings_(settings ? settings : new QSettings())
    , ownsSettings_(settings == nullptr)
{
}

TokenStore::~TokenStore()
{
    if (ownsSettings_) {
        delete settings_;
    }
}

bool TokenStore::save(const TokenSet &tokens)
{
    QJsonObject object;
    object.insert(QStringLiteral("accessToken"), tokens.accessToken);
    object.insert(QStringLiteral("refreshToken"), tokens.refreshToken);
    object.insert(QStringLiteral("expiresAtMs"), static_cast<double>(tokens.expiresAtMs));
    object.insert(QStringLiteral("scope"), tokens.scope);
    object.insert(QStringLiteral("userId"), static_cast<double>(tokens.userId));
    object.insert(QStringLiteral("name"), tokens.name);
    object.insert(QStringLiteral("avatar"), tokens.avatar);

    const QByteArray plain = QJsonDocument(object).toJson(QJsonDocument::Compact);
    const QByteArray cipher = protectForUser(plain);
    if (cipher.isEmpty()) {
        return false;
    }

    settings_->setValue(QString::fromLatin1(kBlobKey),
                        QString::fromLatin1(cipher.toBase64()));
    settings_->setValue(QString::fromLatin1(kExpiresAtKey), tokens.expiresAtMs);
    settings_->setValue(QString::fromLatin1(kScopeKey), tokens.scope);
    settings_->setValue(QString::fromLatin1(kUserIdKey), tokens.userId);
    settings_->setValue(QString::fromLatin1(kNameKey), tokens.name);
    settings_->setValue(QString::fromLatin1(kAvatarKey), tokens.avatar);
    // WR-02: a session is only "saved" when the backend actually committed it.
    // QSettings::sync() is where native writes fail, so its status — not the
    // mere absence of an exception — decides the answer.
    syncSettings();
    return settingsStatus() == QSettings::NoError;
}

std::optional<TokenSet> TokenStore::load() const
{
    const QString encoded =
        settings_->value(QString::fromLatin1(kBlobKey)).toString();
    if (encoded.isEmpty()) {
        return std::nullopt;
    }
    const QByteArray plain = unprotectForUser(QByteArray::fromBase64(encoded.toLatin1()));
    if (plain.isEmpty()) {
        return std::nullopt;
    }
    const QJsonDocument document = QJsonDocument::fromJson(plain);
    if (!document.isObject()) {
        return std::nullopt;
    }
    const QJsonObject object = document.object();

    TokenSet tokens;
    tokens.accessToken = object.value(QStringLiteral("accessToken")).toString();
    tokens.refreshToken = object.value(QStringLiteral("refreshToken")).toString();
    tokens.expiresAtMs = readInt64(object, QStringLiteral("expiresAtMs"));
    tokens.scope = object.value(QStringLiteral("scope")).toString();
    tokens.userId = readInt64(object, QStringLiteral("userId"));
    tokens.name = object.value(QStringLiteral("name")).toString();
    tokens.avatar = object.value(QStringLiteral("avatar")).toString();

    // A partial credential is not a session: refuse it rather than restore a
    // half-signed-in shell.
    if (tokens.accessToken.isEmpty() || tokens.refreshToken.isEmpty()
        || tokens.expiresAtMs <= 0 || tokens.userId <= 0 || tokens.name.isEmpty()) {
        return std::nullopt;
    }
    return tokens;
}

void TokenStore::clear()
{
    settings_->remove(QString::fromLatin1(kBlobKey));
    settings_->remove(QString::fromLatin1(kExpiresAtKey));
    settings_->remove(QString::fromLatin1(kScopeKey));
    settings_->remove(QString::fromLatin1(kUserIdKey));
    settings_->remove(QString::fromLatin1(kNameKey));
    settings_->remove(QString::fromLatin1(kAvatarKey));
    settings_->sync();
}

} // namespace whisper::auth
