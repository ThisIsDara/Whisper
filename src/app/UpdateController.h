#pragma once

// The in-app updater (261209-bs8).
//
// One controller owns the whole update conversation with GitHub: ask the
// public releases API for the newest tag, compare it with this build's
// compiled version, download the matching per-user installer, verify its
// SHA-256 against the released `.sha256` asset, then hand it to Inno Setup in
// fully silent mode and quit so the installer can replace the running files.
//
// It is deliberately boring where it matters:
//   * a failed CHECK is silent (no nagging error, no state change to Failed);
//   * only a failed DOWNLOAD surfaces `failed`, because the user explicitly
//     asked for that install and deserves the truth;
//   * nothing is ever executed before the digest matches the published one;
//   * no release-version or repository literal lives here except the repo
//     slug the API call requires (the current version comes from the build).
//
// `launchInstaller` is the single execution seam: production starts the
// installer detached and calls QCoreApplication::quit(); a test installs its
// own launcher and no process ever starts.

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QUrl>

#include <functional>
#include <memory>

class QCryptographicHash;
class QFile;
class QNetworkAccessManager;
class QNetworkReply;

namespace whisper {

class UpdateController : public QObject
{
    Q_OBJECT

    // `state` is the machine value; `status` is the stable lowercase token QML
    // compares against. QML never needs the C++ enum spelling.
    Q_PROPERTY(int state READ state NOTIFY stateChanged)
    Q_PROPERTY(QString status READ status NOTIFY stateChanged)
    Q_PROPERTY(QString currentVersion READ currentVersion CONSTANT)
    Q_PROPERTY(QString availableVersion READ availableVersion NOTIFY availableVersionChanged)
    Q_PROPERTY(QString errorMessage READ errorMessage NOTIFY errorMessageChanged)
    Q_PROPERTY(bool indicatorVisible READ indicatorVisible NOTIFY stateChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY stateChanged)
    Q_PROPERTY(int progressPercent READ progressPercent NOTIFY progressChanged)
    Q_PROPERTY(qint64 downloadedBytes READ downloadedBytes NOTIFY progressChanged)
    Q_PROPERTY(qint64 totalBytes READ totalBytes NOTIFY progressChanged)

public:
    enum class State {
        Idle,
        Checking,
        Available,
        Downloading,
        Verifying,
        Installing,
        Failed,
    };
    Q_ENUM(State)

    // The newest release as the API describes it. `valid` is false when the
    // payload is malformed or carries no installable setup asset.
    struct ReleaseInfo
    {
        bool valid = false;
        QString tag;
        QString version;
        QUrl setupUrl;
        QUrl checksumUrl;
        qint64 setupSize = 0;
    };

    explicit UpdateController(QObject *parent = nullptr);
    ~UpdateController() override;

    UpdateController(const UpdateController &) = delete;
    UpdateController &operator=(const UpdateController &) = delete;

    int state() const { return static_cast<int>(state_); }
    QString status() const;
    QString currentVersion() const;
    QString availableVersion() const { return availableVersion_; }
    QString errorMessage() const { return errorMessage_; }
    bool indicatorVisible() const;
    bool busy() const;
    int progressPercent() const;
    qint64 downloadedBytes() const { return downloadedBytes_; }
    qint64 totalBytes() const { return totalBytes_; }

    // Test/diagnostic seams. Production calls none of these.
    void setApiUrl(const QUrl &url) { apiUrl_ = url; }
    void setInitialDelayMs(int ms) { initialDelayMs_ = qMax(0, ms); }
    void setCheckIntervalMs(int ms) { checkIntervalMs_ = qMax(0, ms); }
    void setDownloadDirectory(const QString &dir) { downloadDirectory_ = dir; }
    void setInstallerLauncher(
        std::function<bool(const QString &, const QStringList &)> launcher);

    // Pure helpers, public so the suite can pin them without a network.
    static int compareVersions(const QString &left, const QString &right);
    static ReleaseInfo parseLatestRelease(const QByteArray &json);
    // Returns the lowercase 64-character digest, or an empty array when the
    // published file is not a valid sha256sum line.
    static QByteArray parseChecksum(const QByteArray &text);

public slots:
    // Production entry point: schedule the post-launch check and the periodic
    // re-checks. Idempotent.
    void start();
    // Cancel every in-flight request and stop both timers (teardown/quit).
    void stop();
    void checkForUpdates();
    void downloadAndInstall();
    // Hide the current offer without installing, until a newer release appears.
    void dismiss();

signals:
    void stateChanged();
    void availableVersionChanged();
    void errorMessageChanged();
    void progressChanged();
    void checkFinished(bool available);

private:
    void setState(State state);
    void setAvailableVersion(const QString &version);
    void setError(const QString &message);
    void setProgress(qint64 downloaded, qint64 total);
    void beginCheck();
    void handleCheckFinished();
    void beginChecksumFetch();
    void handleChecksumFinished();
    void beginDownload();
    void handleDownloadReadyRead();
    void handleDownloadFinished();
    void reportCheckFailure();
    void failInstall(const QString &message);
    void discardDownload();
    void abortReplies();

    QNetworkAccessManager *network_ = nullptr;
    QNetworkReply *checkReply_ = nullptr;
    QNetworkReply *checksumReply_ = nullptr;
    QNetworkReply *downloadReply_ = nullptr;
    std::unique_ptr<QFile> downloadFile_;
    std::unique_ptr<QCryptographicHash> digest_;

    QTimer initialTimer_;
    QTimer periodicTimer_;
    std::function<bool(const QString &, const QStringList &)> launcher_;

    QUrl apiUrl_;
    QUrl setupUrl_;
    QUrl checksumUrl_;
    QString downloadDirectory_;
    QString availableVersion_;
    QString dismissedVersion_;
    QString errorMessage_;
    QString downloadedFile_;

    QByteArray expectedDigest_;
    // Reset before every download so the digest covers exactly one file.
    QByteArray downloadDigest_;

    qint64 setupSize_ = 0;
    qint64 downloadedBytes_ = 0;
    qint64 totalBytes_ = 0;
    int initialDelayMs_ = 8000;
    int checkIntervalMs_ = 6 * 60 * 60 * 1000;
    bool started_ = false;
    State state_ = State::Idle;
};

} // namespace whisper
