#include "kick/RawFrameLog.h"

#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStandardPaths>

namespace whisper::kick {

namespace {

constexpr char kRedacted[] = "[REDACTED]";

// The D-19 key set: structural auth fields whose VALUES die at the sink.
bool isAuthKey(const QString &key)
{
    const QString lowered = key.toLower();
    return lowered == QStringLiteral("token")
        || lowered == QStringLiteral("authorization")
        || lowered == QStringLiteral("cookie")
        || lowered == QStringLiteral("set-cookie");
}

// Structural walk: auth-keyed STRINGS become [REDACTED]; everything else
// passes through. Chat content lives inside string values the walk never
// enters — a message ABOUT tokens stays byte-intact (corpus fidelity).
QJsonValue redactValue(const QJsonValue &value)
{
    if (value.isObject()) {
        QJsonObject out;
        const QJsonObject object = value.toObject();
        for (auto it = object.begin(); it != object.end(); ++it) {
            out.insert(it.key(),
                        isAuthKey(it.key()) && it.value().isString()
                            ? QJsonValue(QString::fromLatin1(kRedacted))
                            : redactValue(it.value()));
        }
        return out;
    }
    if (value.isArray()) {
        QJsonArray out;
        const QJsonArray array = value.toArray();
        for (const QJsonValue &element : array) {
            out.append(redactValue(element));
        }
        return out;
    }
    return value;
}

} // namespace

RawFrameLog::RawFrameLog() = default;

RawFrameLog::~RawFrameLog()
{
    std::lock_guard lock(mutex_);
    if (file_) {
        file_->close();
    }
}

void RawFrameLog::disable()
{
    std::lock_guard lock(mutex_);
    file_.reset();
}

std::expected<void, RawFrameLog::Error> RawFrameLog::enable(const QString &dirPath,
                                                            qint64 maxLogBytes,
                                                            qint64 purgeAgeMs,
                                                            const QString &fileStem)
{
    std::lock_guard lock(mutex_);
    if (file_) {
        file_->close();
        file_.reset();
    }
    dirPath_ = dirPath;
    fileStem_ = fileStem;
    maxLogBytes_ = maxLogBytes;
    purgeAgeMs_ = purgeAgeMs;

    QDir dir(dirPath_);
    if (!dir.mkpath(QStringLiteral("."))) {
        return std::unexpected(Error{dirPath_, QStringLiteral("cannot create directory")});
    }
    purgeLocked(); // stale files from previous runs die before the first byte
    return openActiveLocked();
}

void RawFrameLog::write(Direction dir, const QString &connId, const QString &frame)
{
    std::lock_guard lock(mutex_);
    if (!file_) {
        return; // D-17: disabled — zero chat-content bytes on disk.
    }
    // A PRIOR write may have crossed the cap: this one rotates first, so
    // the active file never exceeds the cap by more than one record.
    rotateLocked();
    // WR-07: rotation may have lost the sink (reopen failure dropped it
    // to the disabled state) — the honest no-op path, never a dead-handle
    // dereference.
    if (!file_) {
        return;
    }

    QJsonObject record;
    record.insert(QStringLiteral("ts"),
                  QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    record.insert(QStringLiteral("dir"),
                  dir == Direction::Send ? QStringLiteral("send") : QStringLiteral("recv"));
    record.insert(QStringLiteral("conn"), connId);
    record.insert(QStringLiteral("frame"), redactAuthFields(frame));

    file_->write(QJsonDocument(record).toJson(QJsonDocument::Compact));
    file_->write("\n");
    file_->flush();
}

bool RawFrameLog::isEnabled() const
{
    std::lock_guard lock(mutex_);
    return file_ != nullptr;
}

QString RawFrameLog::redactAuthFields(const QString &frame)
{
    const QByteArray bytes = frame.toUtf8();
    const auto doc = QJsonDocument::fromJson(bytes);
    if (doc.isObject()) {
        return QString::fromUtf8(
            QJsonDocument(redactValue(doc.object()).toObject()).toJson(QJsonDocument::Compact));
    }
    // Unparseable line: conservative value-only rewrite. The transport
    // only ever emits well-formed JSON lines, so this path exists so a
    // token can never ride a malformed line to disk.
    static const QRegularExpression valuePattern(
        QStringLiteral(R"re("(token|authorization|cookie|set-cookie)"\s*:\s*"[^"]*")re"),
        QRegularExpression::CaseInsensitiveOption);
    QString out = frame;
    out.replace(valuePattern, QStringLiteral("\"\\1\":\"") + QString::fromLatin1(kRedacted)
                                     + QStringLiteral("\""));
    return out;
}

QString RawFrameLog::defaultDirectory()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
           + QStringLiteral("/raw-frames");
}

void RawFrameLog::rotateLocked()
{
    if (!file_ || file_->size() <= maxLogBytes_) {
        return;
    }
    // Cap crossed (D-18, ~50MB in production): the active file becomes a
    // numbered sibling and a fresh one opens. The active path stays
    // stable — replay tooling globs frames*.jsonl.
    const QString active = file_->fileName();
    QString sibling;
    int n = 1;
    while (true) {
        sibling = QString(QStringLiteral("%1/%2.%3.jsonl"))
                      .arg(dirPath_, fileStem_)
                      .arg(n, 3, 10, QLatin1Char('0'));
        if (!QFile::exists(sibling)) {
            break;
        }
        ++n;
    }
    file_->close();
    if (!QFile::rename(active, sibling)) {
        // Rename failed (an external lock, e.g. antivirus): keep
        // appending to the same file — rotation retries on the next
        // write; records are never dropped.
        qWarning() << "kick: raw-frame rotation rename failed, will retry:"
                   << sibling;
        const auto reopened = openActiveLocked();
        if (!reopened.has_value()) {
            // WR-07: the reopen failed too — drop to the honest disabled
            // state instead of keeping a CLOSED QFile that silently drops
            // every record while isEnabled() still says true. write()
            // takes the no-op path until a fresh enable().
            qWarning() << "kick: raw-frame log reopen failed — sink disabled:"
                       << reopened.error().absFilePath
                       << reopened.error().errorDesc;
            file_.reset();
        }
        return;
    }
    const auto reopened = openActiveLocked();
    if (!reopened.has_value()) {
        // WR-07: same honest-disabled rule on the post-rename path — the
        // renamed history survives on disk; the sink stops pretending.
        qWarning() << "kick: raw-frame log reopen failed — sink disabled:"
                   << reopened.error().absFilePath << reopened.error().errorDesc;
        file_.reset();
        return;
    }
    purgeLocked();
}

void RawFrameLog::purgeLocked()
{
    if (dirPath_.isEmpty()) {
        return;
    }
    // D-18: 7-day retention. The ACTIVE file is open right now — remove()
    // on an open Windows handle fails, so it survives by construction; a
    // stale active file from an old run purges on a fresh enable (the
    // enable path purges BEFORE opening).
    const QDateTime cutoff = QDateTime::currentDateTime().addMSecs(-purgeAgeMs_);
    QDir dir(dirPath_);
    const QFileInfoList entries =
        dir.entryInfoList({fileStem_ + QStringLiteral("*.jsonl")},
                          QDir::Files | QDir::NoDotAndDotDot);
    for (const QFileInfo &info : entries) {
        if (info.lastModified() < cutoff) {
            QFile::remove(info.absoluteFilePath()); // best-effort; rotation retries
        }
    }
}

std::expected<void, RawFrameLog::Error> RawFrameLog::openActiveLocked()
{
    const QString active = dirPath_ + QLatin1Char('/') + fileStem_ + QStringLiteral(".jsonl");
    auto file = std::make_unique<QFile>(active);
    if (!file->open(QIODevice::WriteOnly | QIODevice::Append)) {
        return std::unexpected(Error{active, file->errorString()});
    }
    file_ = std::move(file);
    return {};
}

} // namespace whisper::kick
