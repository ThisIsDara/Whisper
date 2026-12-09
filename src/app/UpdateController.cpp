#include "app/UpdateController.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>

#include <algorithm>
#include <cctype>
#include <utility>

namespace whisper {

namespace {

// The public repository the API call names. This is deliberately the only
// hard-coded endpoint: every asset URL arrives in the release payload.
constexpr auto kReleasesApiUrl =
    "https://api.github.com/repos/ThisIsDara/Whisper/releases/latest";
constexpr int kApiTimeoutMs = 15'000;
constexpr int kAssetTimeoutMs = 10 * 60 * 1000;
constexpr qint64 kMaxChecksumBytes = 4096;

QByteArray userAgent()
{
    const QString version = QCoreApplication::applicationVersion().trimmed();
    return (version.isEmpty() ? QStringLiteral("Whisper")
                              : QStringLiteral("Whisper/") + version)
        .toUtf8();
}

QString defaultDownloadDirectory()
{
    QString base = QStandardPaths::writableLocation(QStandardPaths::TempLocation);
    if (base.isEmpty()) {
        base = QDir::tempPath();
    }
    return base + QStringLiteral("/WhisperUpdate");
}

QString sanitizedVersion(const QString &version)
{
    QString safe = version;
    safe.replace(QRegularExpression(QStringLiteral("[^0-9A-Za-z._-]")),
                 QStringLiteral("_"));
    return safe;
}

} // namespace

UpdateController::UpdateController(QObject *parent)
    : QObject(parent)
    , network_(new QNetworkAccessManager(this))
    , apiUrl_(QString::fromLatin1(kReleasesApiUrl))
    , downloadDirectory_(defaultDownloadDirectory())
{
    // Production execution seam: launch the verified installer detached, then
    // quit so it can replace this process's files. /CLOSEAPPLICATIONS lets
    // Inno's Restart Manager close us gracefully if we are still shutting down;
    // /RESTARTAPPLICATIONS brings the updated build back.
    launcher_ = [](const QString &path, const QStringList &args) {
        const bool started = QProcess::startDetached(path, args);
        if (started) {
            QCoreApplication::quit();
        }
        return started;
    };

    initialTimer_.setSingleShot(true);
    connect(&initialTimer_, &QTimer::timeout, this, &UpdateController::checkForUpdates);

    periodicTimer_.setSingleShot(false);
    connect(&periodicTimer_, &QTimer::timeout, this, [this] {
        if (state_ == State::Idle) {
            checkForUpdates();
        }
    });
}

UpdateController::~UpdateController()
{
    stop();
}

QString UpdateController::currentVersion() const
{
    return QCoreApplication::applicationVersion().trimmed();
}

QString UpdateController::status() const
{
    switch (state_) {
    case State::Idle:
        return QStringLiteral("idle");
    case State::Checking:
        return QStringLiteral("checking");
    case State::Available:
        return QStringLiteral("available");
    case State::Downloading:
        return QStringLiteral("downloading");
    case State::Verifying:
        return QStringLiteral("verifying");
    case State::Installing:
        return QStringLiteral("installing");
    case State::Failed:
        return QStringLiteral("failed");
    }
    return QStringLiteral("idle");
}

bool UpdateController::indicatorVisible() const
{
    switch (state_) {
    case State::Downloading:
    case State::Verifying:
    case State::Installing:
    case State::Failed:
        return true;
    case State::Available:
        return !availableVersion_.isEmpty()
               && availableVersion_ != dismissedVersion_;
    case State::Idle:
    case State::Checking:
        return false;
    }
    return false;
}

bool UpdateController::busy() const
{
    return state_ == State::Checking || state_ == State::Downloading
           || state_ == State::Verifying;
}

int UpdateController::progressPercent() const
{
    if (totalBytes_ <= 0) {
        return 0;
    }
    const qint64 percent = downloadedBytes_ * 100 / totalBytes_;
    return static_cast<int>(std::clamp<qint64>(percent, 0, 100));
}

void UpdateController::setInstallerLauncher(
    std::function<bool(const QString &, const QStringList &)> launcher)
{
    launcher_ = std::move(launcher);
}

void UpdateController::start()
{
    if (started_) {
        return;
    }
    started_ = true;
    if (initialDelayMs_ <= 0) {
        checkForUpdates();
    } else {
        initialTimer_.start(initialDelayMs_);
    }
    if (checkIntervalMs_ > 0) {
        periodicTimer_.start(checkIntervalMs_);
    }
}

void UpdateController::stop()
{
    initialTimer_.stop();
    periodicTimer_.stop();
    abortReplies();
    if (downloadFile_) {
        downloadFile_->close();
    }
    downloadFile_.reset();
    digest_.reset();
}

void UpdateController::checkForUpdates()
{
    if (state_ == State::Checking || state_ == State::Downloading
        || state_ == State::Verifying || state_ == State::Installing
        || state_ == State::Available) {
        return;
    }
    beginCheck();
}

void UpdateController::beginCheck()
{
    setError(QString());
    setState(State::Checking);

    QNetworkRequest request(apiUrl_);
    request.setHeader(QNetworkRequest::UserAgentHeader, userAgent());
    request.setRawHeader("Accept", "application/vnd.github+json");
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setTransferTimeout(kApiTimeoutMs);

    checkReply_ = network_->get(request);
    connect(checkReply_, &QNetworkReply::finished, this,
            &UpdateController::handleCheckFinished);
}

void UpdateController::handleCheckFinished()
{
    QNetworkReply *reply = checkReply_;
    if (reply == nullptr) {
        return;
    }
    checkReply_ = nullptr;
    reply->deleteLater();

    const int httpStatus =
        reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray body = reply->readAll();
    if (reply->error() != QNetworkReply::NoError || httpStatus != 200) {
        reportCheckFailure();
        return;
    }

    const ReleaseInfo info = parseLatestRelease(body);
    if (!info.valid || info.version.isEmpty()) {
        reportCheckFailure();
        return;
    }

    if (compareVersions(info.version, currentVersion()) <= 0) {
        setAvailableVersion(QString());
        setState(State::Idle);
        emit checkFinished(false);
        return;
    }

    setupUrl_ = info.setupUrl;
    checksumUrl_ = info.checksumUrl;
    setupSize_ = info.setupSize;
    setError(QString());
    setAvailableVersion(info.version);
    setState(State::Available);
    emit checkFinished(true);
}

void UpdateController::reportCheckFailure()
{
    // A failed check is not the user's problem: no error state, no bar, no
    // message. The next periodic check simply tries again.
    setAvailableVersion(QString());
    setState(State::Idle);
    emit checkFinished(false);
}

void UpdateController::downloadAndInstall()
{
    if (busy() || state_ == State::Installing) {
        return;
    }
    if (availableVersion_.isEmpty() || !setupUrl_.isValid()
        || !checksumUrl_.isValid()) {
        return;
    }
    setError(QString());
    setProgress(0, setupSize_);
    beginChecksumFetch();
}

void UpdateController::beginChecksumFetch()
{
    setState(State::Downloading);

    QNetworkRequest request(checksumUrl_);
    request.setHeader(QNetworkRequest::UserAgentHeader, userAgent());
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setTransferTimeout(kApiTimeoutMs);

    checksumReply_ = network_->get(request);
    connect(checksumReply_, &QNetworkReply::finished, this,
            &UpdateController::handleChecksumFinished);
}

void UpdateController::handleChecksumFinished()
{
    QNetworkReply *reply = checksumReply_;
    if (reply == nullptr) {
        return;
    }
    checksumReply_ = nullptr;
    reply->deleteLater();

    const int httpStatus =
        reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray body = reply->readAll();
    if (reply->error() != QNetworkReply::NoError || httpStatus != 200
        || body.size() > kMaxChecksumBytes) {
        failInstall(QStringLiteral("Could not read the update checksum."));
        return;
    }

    const QByteArray digest = parseChecksum(body);
    if (digest.isEmpty()) {
        failInstall(QStringLiteral("The update checksum is malformed."));
        return;
    }

    expectedDigest_ = digest;
    beginDownload();
}

void UpdateController::beginDownload()
{
    QDir directory(downloadDirectory_);
    if (!directory.exists() && !directory.mkpath(QStringLiteral("."))) {
        failInstall(QStringLiteral("Could not prepare the download folder."));
        return;
    }

    downloadedFile_ = directory.filePath(
        QStringLiteral("Whisper-") + sanitizedVersion(availableVersion_)
        + QStringLiteral("-setup.exe"));
    discardDownload();

    downloadFile_ = std::make_unique<QFile>(downloadedFile_);
    if (!downloadFile_->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        downloadFile_.reset();
        failInstall(QStringLiteral("Could not create the update file."));
        return;
    }

    digest_ = std::make_unique<QCryptographicHash>(QCryptographicHash::Sha256);
    downloadedBytes_ = 0;
    totalBytes_ = setupSize_;
    setProgress(0, totalBytes_);

    QNetworkRequest request(setupUrl_);
    request.setHeader(QNetworkRequest::UserAgentHeader, userAgent());
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setTransferTimeout(kAssetTimeoutMs);

    downloadReply_ = network_->get(request);
    connect(downloadReply_, &QNetworkReply::readyRead, this,
            &UpdateController::handleDownloadReadyRead);
    connect(downloadReply_, &QNetworkReply::downloadProgress, this,
            [this](qint64, qint64 total) {
                // Only the network total is trusted here. Its byte count is
                // bytes received, while downloadedBytes_ counts bytes actually
                // written to disk; adopting both would double-count.
                if (total > 0 && total != totalBytes_) {
                    setProgress(downloadedBytes_, total);
                }
            });
    connect(downloadReply_, &QNetworkReply::finished, this,
            &UpdateController::handleDownloadFinished);
    setState(State::Downloading);
}

void UpdateController::handleDownloadReadyRead()
{
    if (downloadReply_ == nullptr || !downloadFile_ || !digest_) {
        return;
    }
    const QByteArray chunk = downloadReply_->readAll();
    if (chunk.isEmpty()) {
        return;
    }
    digest_->addData(chunk);
    if (downloadFile_->write(chunk) != chunk.size()) {
        // Abort; the finished handler turns the error into one honest failure.
        downloadReply_->abort();
        return;
    }
    // setProgress owns both counters: assigning downloadedBytes_ first would
    // make its no-change check swallow the only signal the bar ever receives,
    // leaving a long download pinned at the pre-download percentage.
    setProgress(downloadedBytes_ + chunk.size(),
                totalBytes_ > 0 ? totalBytes_ : setupSize_);
}

void UpdateController::handleDownloadFinished()
{
    QNetworkReply *reply = downloadReply_;
    if (reply == nullptr) {
        return;
    }
    downloadReply_ = nullptr;
    reply->deleteLater();

    const bool networkError = reply->error() != QNetworkReply::NoError;
    const int httpStatus =
        reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();

    // A short tail can arrive after the last readyRead; hash and write it while
    // the file is still open. Closing first would reject the tail and fail an
    // otherwise intact download.
    const QByteArray tail = reply->readAll();
    bool writeFailed = false;
    if (!tail.isEmpty()) {
        if (digest_) {
            digest_->addData(tail);
        }
        if (!downloadFile_ || downloadFile_->write(tail) != tail.size()) {
            writeFailed = true;
        } else {
            setProgress(downloadedBytes_ + tail.size(),
                        totalBytes_ > 0 ? totalBytes_ : setupSize_);
        }
    }

    if (downloadFile_) {
        downloadFile_->close();
    }

    if (networkError || writeFailed
        || (httpStatus != 0 && httpStatus != 200)) {
        failInstall(QStringLiteral("The update download failed."));
        return;
    }

    downloadFile_.reset();

    if (!digest_) {
        failInstall(QStringLiteral("The update could not be verified."));
        return;
    }
    setState(State::Verifying);
    const QByteArray actual = digest_->result().toHex();
    digest_.reset();

    if (actual != expectedDigest_) {
        failInstall(QStringLiteral("The update failed its integrity check."));
        return;
    }

    if (!launcher_) {
        failInstall(QStringLiteral("No installer is available."));
        return;
    }

    setState(State::Installing);
    const QStringList arguments = {
        QStringLiteral("/VERYSILENT"),
        QStringLiteral("/SUPPRESSMSGBOXES"),
        QStringLiteral("/NORESTART"),
        QStringLiteral("/CLOSEAPPLICATIONS"),
        QStringLiteral("/RESTARTAPPLICATIONS"),
    };
    if (!launcher_(downloadedFile_, arguments)) {
        failInstall(QStringLiteral("The installer could not be started."));
        return;
    }
}

void UpdateController::failInstall(const QString &message)
{
    if (downloadReply_ != nullptr) {
        QNetworkReply *reply = downloadReply_;
        downloadReply_ = nullptr;
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    if (downloadFile_) {
        downloadFile_->close();
    }
    downloadFile_.reset();
    digest_.reset();
    discardDownload();
    setProgress(0, 0);
    setError(message);
    setState(State::Failed);
}

void UpdateController::discardDownload()
{
    if (!downloadedFile_.isEmpty()) {
        QFile::remove(downloadedFile_);
    }
}

void UpdateController::dismiss()
{
    if (availableVersion_.isEmpty()) {
        return;
    }
    dismissedVersion_ = availableVersion_;
    if (state_ == State::Available || state_ == State::Failed) {
        setProgress(0, 0);
        setError(QString());
        setState(State::Idle);
    }
    // A dismiss changes the indicator decision even when the state is already
    // Idle (the state setter above may have done nothing).
    emit stateChanged();
}

void UpdateController::abortReplies()
{
    const auto abortOne = [this](QNetworkReply *&slot) {
        if (slot == nullptr) {
            return;
        }
        QNetworkReply *reply = slot;
        slot = nullptr;
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    };
    abortOne(checkReply_);
    abortOne(checksumReply_);
    abortOne(downloadReply_);
}

void UpdateController::setState(State state)
{
    if (state_ == state) {
        return;
    }
    state_ = state;
    emit stateChanged();
}

void UpdateController::setAvailableVersion(const QString &version)
{
    if (availableVersion_ == version) {
        return;
    }
    availableVersion_ = version;
    emit availableVersionChanged();
}

void UpdateController::setError(const QString &message)
{
    if (errorMessage_ == message) {
        return;
    }
    errorMessage_ = message;
    emit errorMessageChanged();
}

void UpdateController::setProgress(qint64 downloaded, qint64 total)
{
    if (downloaded == downloadedBytes_ && total == totalBytes_) {
        return;
    }
    downloadedBytes_ = downloaded;
    totalBytes_ = total;
    emit progressChanged();
}

int UpdateController::compareVersions(const QString &left, const QString &right)
{
    const auto parse = [](QString value) {
        value = value.trimmed();
        if (value.startsWith(QLatin1Char('v'))
            || value.startsWith(QLatin1Char('V'))) {
            value.remove(0, 1);
        }
        const int dash = value.indexOf(QLatin1Char('-'));
        if (dash >= 0) {
            value = value.left(dash);
        }
        const int plus = value.indexOf(QLatin1Char('+'));
        if (plus >= 0) {
            value = value.left(plus);
        }
        QList<int> parts;
        const QStringList pieces = value.split(QLatin1Char('.'), Qt::KeepEmptyParts);
        parts.reserve(pieces.size());
        for (const QString &piece : pieces) {
            bool ok = false;
            const int number = piece.toInt(&ok);
            parts.append(ok ? number : 0);
        }
        return parts;
    };

    const QList<int> a = parse(left);
    const QList<int> b = parse(right);
    const int count = qMax(a.size(), b.size());
    for (int index = 0; index < count; ++index) {
        const int aPart = index < a.size() ? a.at(index) : 0;
        const int bPart = index < b.size() ? b.at(index) : 0;
        if (aPart < bPart) {
            return -1;
        }
        if (aPart > bPart) {
            return 1;
        }
    }
    return 0;
}

UpdateController::ReleaseInfo UpdateController::parseLatestRelease(
    const QByteArray &json)
{
    ReleaseInfo info;

    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(json, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        return info;
    }

    const QJsonObject root = document.object();
    QString tag = root.value(QStringLiteral("tag_name")).toString().trimmed();
    if (tag.startsWith(QLatin1Char('v')) || tag.startsWith(QLatin1Char('V'))) {
        tag.remove(0, 1);
    }
    if (tag.isEmpty()) {
        return info;
    }

    const QString setupName =
        QStringLiteral("Whisper-") + tag + QStringLiteral("-setup.exe");
    const QString checksumName = setupName + QStringLiteral(".sha256");

    QUrl setupUrl;
    QUrl checksumUrl;
    qint64 setupSize = 0;
    const QJsonArray assets = root.value(QStringLiteral("assets")).toArray();
    for (const QJsonValue &value : assets) {
        const QJsonObject asset = value.toObject();
        const QString name = asset.value(QStringLiteral("name")).toString();
        const QString url =
            asset.value(QStringLiteral("browser_download_url")).toString();
        if (url.isEmpty()) {
            continue;
        }
        if (name == setupName) {
            setupUrl = QUrl(url);
            setupSize = static_cast<qint64>(
                asset.value(QStringLiteral("size")).toDouble());
        } else if (name == checksumName) {
            checksumUrl = QUrl(url);
        }
    }

    // No installable, verifiable pair means there is nothing to offer.
    if (!setupUrl.isValid() || !checksumUrl.isValid()) {
        return info;
    }

    info.valid = true;
    info.tag = QStringLiteral("v") + tag;
    info.version = tag;
    info.setupUrl = setupUrl;
    info.checksumUrl = checksumUrl;
    info.setupSize = setupSize;
    return info;
}

QByteArray UpdateController::parseChecksum(const QByteArray &text)
{
    const QByteArray trimmed = text.trimmed();
    if (trimmed.isEmpty()) {
        return {};
    }
    int end = 0;
    while (end < trimmed.size()
           && trimmed.at(end) != ' ' && trimmed.at(end) != '\t') {
        ++end;
    }
    const QByteArray token = trimmed.left(end);
    if (token.size() != 64) {
        return {};
    }
    for (const char character : token) {
        const int lowered = std::tolower(static_cast<unsigned char>(character));
        const bool hex = (lowered >= '0' && lowered <= '9')
                         || (lowered >= 'a' && lowered <= 'f');
        if (!hex) {
            return {};
        }
    }
    return token.toLower();
}

} // namespace whisper
