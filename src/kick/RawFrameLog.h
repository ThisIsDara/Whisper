#pragma once

// The redacted raw-frame corpus sink (01-03 Task 1, D-17..D-19): JSONL
// records {"ts","dir","conn","frame"} under QStandardPaths
// AppDataLocation /raw-frames/, OFF by default — zero chat-content bytes
// on disk unless the user opts in. When on, redactAuthFields strips
// token/authorization/cookie VALUES at the sink BEFORE serialize (chat
// content stays intact — corpus fidelity); ~50MB rotation and a 7-day
// purge bound the surface. FileLogger's shape (enable/disable + typed
// error + serialized writes) with C++23 std::expected.

#include <QFile>
#include <QString>
#include <QtGlobal>

#include <expected>
#include <memory>
#include <mutex>

namespace whisper::kick {

class RawFrameLog
{
public:
    struct Error {
        QString absFilePath;
        QString errorDesc;
    };

    enum class Direction {
        Send,
        Recv,
    };

    static constexpr qint64 kDefaultMaxLogBytes = 50 * 1024 * 1024;
    static constexpr qint64 kDefaultPurgeAgeMs = 7LL * 24 * 60 * 60 * 1000;

    RawFrameLog();
    ~RawFrameLog(); // closes the file; never deletes history

    RawFrameLog(const RawFrameLog &) = delete;
    RawFrameLog &operator=(const RawFrameLog &) = delete;

    void disable();

    // dirPath: the raw-frames directory (created when missing). The cap
    // and purge age are injectable so fixture tests can force tiny
    // rotation/purge windows (D-18's mechanism) without waiting on the
    // real 50MB / 7-day numbers.
    std::expected<void, Error> enable(const QString &dirPath,
                                      qint64 maxLogBytes = kDefaultMaxLogBytes,
                                      qint64 purgeAgeMs = kDefaultPurgeAgeMs,
                                      const QString &fileStem = QStringLiteral("frames"));

    // No-op while disabled (D-17). Serialized by mutex; flush per record.
    void write(Direction dir, const QString &connId, const QString &frame);

    [[nodiscard]] bool isEnabled() const;

    // Pure: token/authorization/cookie VALUES → "[REDACTED]" (chat
    // content intact, D-19). Valid JSON lines are walked structurally —
    // a chat message *about* tokens never trips the walk, because
    // user content lives inside string values the walk does not enter.
    // Unparseable lines get a conservative value-only rewrite: the
    // transport only ever emits well-formed lines, so that path exists
    // so a token can never ride a malformed line to disk.
    [[nodiscard]] static QString redactAuthFields(const QString &frame);

    // The on-disk home: QStandardPaths AppDataLocation + "/raw-frames".
    [[nodiscard]] static QString defaultDirectory();

private:
    // Caller holds mutex_.
    void rotateLocked();
    void purgeLocked();
    std::expected<void, Error> openActiveLocked();

    mutable std::mutex mutex_;
    std::unique_ptr<QFile> file_;
    QString dirPath_;
    QString fileStem_ = QStringLiteral("frames");
    qint64 maxLogBytes_ = kDefaultMaxLogBytes;
    qint64 purgeAgeMs_ = kDefaultPurgeAgeMs;
};

} // namespace whisper::kick
