#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>

namespace whisper::diagnostics {

// The single redaction and persistence boundary for protocol-freeze fixtures.
// Serialization and leak validation happen in memory before QSaveFile is
// constructed, and publication is atomic.
class FixtureWriter
{
public:
    static QJsonValue redactedBodyValue(const QByteArray &body);
    static bool fixturesLeakFree(const QString &text);

    static bool writeFixture(const QString &dirPath, const QString &name,
                             const QJsonObject &root, QString *errorText);

    // Test-only seam: a non-negative failAfterBytes forces failure only after
    // QSaveFile has opened and written that many bytes to its temporary file.
    // Production callers always use writeFixture().
    static bool writeFixtureWithFaultForTest(const QString &dirPath, const QString &name,
                                             const QJsonObject &root, qint64 failAfterBytes,
                                             QString *errorText);
};

} // namespace whisper::diagnostics
