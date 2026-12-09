#pragma once

// The one helper that turns a secret into a storable string (D5-27).
//
// Both halves are the existing DPAPI free functions TokenStore already owns
// (auth/TokenStore.h) wrapped in base64 — "move nothing, reuse the one
// implementation". Anything that persists a secret (the proxy password today,
// the bearer token's own store tomorrow) goes through here rather than
// inventing a second at-rest scheme.
//
// DPAPI is per-user AND per-machine. A profile carried to another Windows
// account or machine cannot open a blob; openForUser reports that explicitly
// (false) instead of pretending the secret was simply empty, so a caller can
// surface "stored secret unavailable" rather than looping on a doomed auth.
//
// The TokenStore discipline carries over unchanged: neither the plaintext nor
// the ciphertext is ever logged, and every failure is an empty/false result —
// never an exception and never a partially decrypted value.

#include <QByteArray>
#include <QString>

#include "auth/TokenStore.h"

namespace whisper::auth {

// base64(protectForUser(plain)). Empty when `plain` is empty or protection
// fails; an empty result is always "nothing stored", never a successful save.
inline QString sealForUser(const QString &plain)
{
    if (plain.isEmpty()) {
        return QString();
    }
    const QByteArray cipher = protectForUser(plain.toUtf8());
    if (cipher.isEmpty()) {
        return QString();
    }
    return QString::fromLatin1(cipher.toBase64());
}

// Opens a value produced by sealForUser. Returns false when the stored blob is
// present but cannot be decrypted (another user/machine, or corruption),
// leaving `plain` empty. A null `plain` is allowed for a pure "is it openable"
// probe.
inline bool openForUser(const QString &encoded, QString *plain)
{
    if (plain != nullptr) {
        plain->clear();
    }
    if (encoded.isEmpty()) {
        return false;
    }
    const QByteArray cipher = QByteArray::fromBase64(encoded.toLatin1());
    if (cipher.isEmpty()) {
        return false;
    }
    const QByteArray decrypted = unprotectForUser(cipher);
    if (decrypted.isEmpty()) {
        return false;
    }
    if (plain != nullptr) {
        *plain = QString::fromUtf8(decrypted);
    }
    return true;
}

} // namespace whisper::auth
