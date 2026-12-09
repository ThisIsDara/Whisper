#include "diagnostics/FixtureWriter.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QRegularExpression>
#include <QSaveFile>

namespace whisper::diagnostics {
namespace {

constexpr char kRedacted[] = "[REDACTED]";
constexpr char kRedactedEmail[] = "[REDACTED_EMAIL]";
constexpr char kRedactedBearer[] = "[REDACTED_BEARER]";
constexpr char kRedactedJwt[] = "[REDACTED_JWT]";

bool isRedactionMarker(const QString &value)
{
    return value == QLatin1String(kRedacted)
           || value == QLatin1String(kRedactedEmail)
           || value == QLatin1String(kRedactedBearer)
           || value == QLatin1String(kRedactedJwt);
}

bool sensitiveKey(const QString &key)
{
    const QString lowered = key.toLower();
    static const char *const kNeedles[] = {
        "token",       "authorization", "client_secret", "secret",
        "email",       "e_mail",        "e-mail",       "password",
    };
    for (const char *needle : kNeedles) {
        if (lowered.contains(QLatin1String(needle))) {
            return true;
        }
    }
    return lowered == QLatin1String("code")
           || lowered == QLatin1String("verifier")
           || lowered == QLatin1String("code_verifier");
}

const QRegularExpression &emailPattern()
{
    static const QRegularExpression pattern(
        QStringLiteral("[A-Za-z0-9._%+\\-]+@[A-Za-z0-9.\\-]+\\.[A-Za-z]{2,}"));
    return pattern;
}

const QRegularExpression &bearerPattern()
{
    static const QRegularExpression pattern(
        QStringLiteral("\\bBearer[ \\t]+[A-Za-z0-9._~+/=-]+"),
        QRegularExpression::CaseInsensitiveOption);
    return pattern;
}

const QRegularExpression &authorizationSchemePattern()
{
    static const QRegularExpression pattern(
        QStringLiteral(
            "(\\bAuthorization[ \\t]*[:=][ \\t]*)(?:Bearer|Basic)[ \\t]+[A-Za-z0-9._~+/=-]+"),
        QRegularExpression::CaseInsensitiveOption);
    return pattern;
}

const QRegularExpression &jwtPattern()
{
    static const QRegularExpression pattern(
        QStringLiteral(
            "(?<![A-Za-z0-9_-])eyJ[A-Za-z0-9_-]*\\.[A-Za-z0-9_-]+\\.[A-Za-z0-9_-]+"
            "(?![A-Za-z0-9_-])"));
    return pattern;
}

// Covers credential assignments in non-JSON text and inside JSON string values,
// e.g. access_token=..., "client_secret": "...", or Authorization: ....
const QRegularExpression &credentialAssignmentPattern()
{
    static const QRegularExpression pattern(
        QStringLiteral(
            "(\"?(?:[A-Za-z0-9_-]*token[A-Za-z0-9_-]*|authorization|client[_-]?secret|"
            "secret|e[-_]?mail|password|code|code_verifier|verifier)\"?[ \\t]*[:=][ \\t]*)"
            "(\"(?:\\\\.|[^\"\\\\])*\"|'(?:\\\\.|[^'\\\\])*'|"
            "\\[REDACTED(?:_[A-Z]+)?\\]|[^\\s,;&}\\]]+)"),
        QRegularExpression::CaseInsensitiveOption);
    return pattern;
}

QString withoutAssignmentQuotes(const QString &value)
{
    if (value.size() >= 2) {
        const QChar first = value.front();
        const QChar last = value.back();
        if ((first == QLatin1Char('"') && last == QLatin1Char('"'))
            || (first == QLatin1Char('\'') && last == QLatin1Char('\''))) {
            return value.mid(1, value.size() - 2);
        }
    }
    return value;
}

bool containsSecretText(const QString &text)
{
    if (emailPattern().match(text).hasMatch()
        || authorizationSchemePattern().match(text).hasMatch()
        || bearerPattern().match(text).hasMatch()
        || jwtPattern().match(text).hasMatch()) {
        return true;
    }

    auto matchIt = credentialAssignmentPattern().globalMatch(text);
    while (matchIt.hasNext()) {
        const QRegularExpressionMatch match = matchIt.next();
        if (!isRedactionMarker(withoutAssignmentQuotes(match.captured(2)))) {
            return true;
        }
    }
    return false;
}

QString redactSecretText(const QString &text)
{
    QString out = text;
    out.replace(authorizationSchemePattern(), QStringLiteral("\\1") + QLatin1String(kRedacted));
    out.replace(bearerPattern(), QLatin1String(kRedactedBearer));
    out.replace(jwtPattern(), QLatin1String(kRedactedJwt));
    out.replace(emailPattern(), QLatin1String(kRedactedEmail));
    out.replace(credentialAssignmentPattern(), QStringLiteral("\\1") + QLatin1String(kRedacted));
    return out;
}

bool valueLeakFree(const QJsonValue &value)
{
    if (value.isObject()) {
        const QJsonObject object = value.toObject();
        for (auto it = object.begin(); it != object.end(); ++it) {
            if (containsSecretText(it.key())) {
                return false;
            }
            if (sensitiveKey(it.key())) {
                if (!it.value().isString()
                    || !isRedactionMarker(it.value().toString())) {
                    return false;
                }
            }
            if (!valueLeakFree(it.value())) {
                return false;
            }
        }
        return true;
    }
    if (value.isArray()) {
        for (const QJsonValue &item : value.toArray()) {
            if (!valueLeakFree(item)) {
                return false;
            }
        }
        return true;
    }
    if (value.isString()) {
        return !containsSecretText(value.toString());
    }
    return true;
}

QJsonValue redactValue(const QJsonValue &value)
{
    if (value.isObject()) {
        const QJsonObject source = value.toObject();
        QJsonObject out;
        for (auto it = source.begin(); it != source.end(); ++it) {
            if (sensitiveKey(it.key())) {
                out.insert(it.key(), QLatin1String(kRedacted));
            } else {
                out.insert(it.key(), redactValue(it.value()));
            }
        }
        return out;
    }
    if (value.isArray()) {
        QJsonArray out;
        for (const QJsonValue &item : value.toArray()) {
            out.append(redactValue(item));
        }
        return out;
    }
    if (value.isString()) {
        return redactSecretText(value.toString());
    }
    return value;
}

bool fail(QString *errorText, const QString &message)
{
    if (errorText != nullptr) {
        *errorText = message;
    }
    return false;
}

bool writeFixtureImpl(const QString &dirPath, const QString &name, const QJsonObject &root,
                      qint64 failAfterBytes, QString *errorText)
{
    // This is the security boundary: serialize and validate every byte before
    // constructing QSaveFile, let alone opening a destination or temporary file.
    const QByteArray bytes = QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (!FixtureWriter::fixturesLeakFree(QString::fromUtf8(bytes))) {
        return fail(errorText, QStringLiteral("redaction check failed for ") + name);
    }

    const QString path = dirPath + QLatin1Char('/') + name;
    QSaveFile file(path);
    // Never trade away atomicity for a read-only-directory fallback.
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly)) {
        return fail(errorText, file.errorString());
    }

    qint64 offset = 0;
    while (offset < bytes.size()) {
        qint64 chunkSize = bytes.size() - offset;
        if (failAfterBytes >= 0) {
            chunkSize = qMin(chunkSize, failAfterBytes - offset);
        }
        if (chunkSize <= 0) {
            file.cancelWriting();
            return fail(errorText, QStringLiteral("injected write failure for ") + name);
        }

        const qint64 written = file.write(bytes.constData() + offset, chunkSize);
        if (written != chunkSize) {
            const QString error = file.errorString();
            file.cancelWriting();
            return fail(errorText, error);
        }
        offset += written;

        if (failAfterBytes >= 0 && offset >= failAfterBytes) {
            file.cancelWriting();
            return fail(errorText, QStringLiteral("injected write failure for ") + name);
        }
    }

    // A fail point beyond the document length still exercises the post-open
    // path, but can only fail after every byte has reached the temporary file.
    if (failAfterBytes >= 0) {
        file.cancelWriting();
        return fail(errorText, QStringLiteral("injected write failure for ") + name);
    }

    if (!file.flush()) {
        const QString error = file.errorString();
        file.cancelWriting();
        return fail(errorText, error);
    }
    if (!file.commit()) {
        return fail(errorText, file.errorString());
    }
    return true;
}

} // namespace

QJsonValue FixtureWriter::redactedBodyValue(const QByteArray &body)
{
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error == QJsonParseError::NoError && !document.isNull()) {
        if (document.isObject()) {
            return redactValue(document.object());
        }
        if (document.isArray()) {
            return redactValue(document.array());
        }
    }
    // Preserve the existing non-JSON behavior: one scrubbed string value.
    return QJsonValue(redactSecretText(QString::fromUtf8(body)));
}

bool FixtureWriter::fixturesLeakFree(const QString &text)
{
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(text.toUtf8(), &parseError);
    if (parseError.error == QJsonParseError::NoError && !document.isNull()) {
        if (document.isObject()) {
            return valueLeakFree(document.object());
        }
        if (document.isArray()) {
            return valueLeakFree(document.array());
        }
    }
    return !containsSecretText(text);
}

bool FixtureWriter::writeFixture(const QString &dirPath, const QString &name,
                                 const QJsonObject &root, QString *errorText)
{
    return writeFixtureImpl(dirPath, name, root, -1, errorText);
}

bool FixtureWriter::writeFixtureWithFaultForTest(const QString &dirPath, const QString &name,
                                                 const QJsonObject &root, qint64 failAfterBytes,
                                                 QString *errorText)
{
    return writeFixtureImpl(dirPath, name, root, failAfterBytes, errorText);
}

} // namespace whisper::diagnostics
