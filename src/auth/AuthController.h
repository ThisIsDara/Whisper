#pragma once

#include "auth/TokenStore.h"
#include "kick/KickAuth.h"

#include <QByteArray>
#include <QJSEngine>
#include <QObject>
#include <QQmlEngine>
#include <QString>
#include <QTimer>
#include <QtQml/qqmlregistration.h>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace whisper {

namespace kick {
class KickAuthClient;
class LoopbackServer;
} // namespace kick

namespace auth {

// The identity state the shell sees. Copied from ThemeController's QML
// singleton idiom (QML_ELEMENT/QML_SINGLETON, cached instance(), create()),
// plus the generation/supersede guard KickChatSource uses for its session.
//
// Every async completion captures `authGeneration_` and drops if it is stale:
// beginLogin(), cancelLogin() and signOut() each bump it, so a late token,
// profile or refresh reply can never resurrect a cancelled or signed-out
// session (T-04-06, T-04-08).
class AuthController : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(bool signedIn READ signedIn NOTIFY signedInChanged)
    Q_PROPERTY(QString displayName READ displayName NOTIFY displayNameChanged)
    Q_PROPERTY(qint64 userId READ userId NOTIFY userIdChanged)
    Q_PROPERTY(QString avatarUrl READ avatarUrl NOTIFY avatarUrlChanged)
    Q_PROPERTY(bool loginInFlight READ loginInFlight NOTIFY loginInFlightChanged)
    Q_PROPERTY(QString authError READ authError NOTIFY authErrorChanged)

public:
    using RefreshCallback = std::function<void(bool)>;
    using RefreshSender =
        std::function<void(const QByteArray &,
                           std::function<void(std::optional<kick::TokenResponse>)>)>;

    // Test seam only: replaces the network half of refreshIfNeeded so the
    // single-flight contract can be proved offline. Production leaves it unset.
    explicit AuthController(QObject *parent = nullptr);
    AuthController(std::unique_ptr<TokenStore> store,
                   std::unique_ptr<kick::KickAuthClient> client,
                   QObject *parent = nullptr);
    ~AuthController() override;

    AuthController(const AuthController &) = delete;
    AuthController &operator=(const AuthController &) = delete;

    static AuthController *instance();
    static AuthController *create(QQmlEngine *qmlEngine, QJSEngine *jsEngine);
    // Deletes the cached instance if the QML engine did not already own it.
    // Called by Application::teardown after the engine is reset.
    static void destroyInstance();

    bool signedIn() const { return signedIn_; }
    QString displayName() const { return displayName_; }
    qint64 userId() const { return userId_; }
    QString avatarUrl() const { return avatarUrl_; }
    bool loginInFlight() const { return loginInFlight_; }
    QString authError() const { return authError_; }

    // Loads the stored blob (or degrades to signed out) and arms a refresh
    // when the token is inside its margin. Called by Application before the
    // engine loads.
    void restore();

    Q_INVOKABLE void beginLogin();
    Q_INVOKABLE void cancelLogin();
    Q_INVOKABLE void signOut();

    // Single-flight: one refresh in flight; concurrent callers join it. No
    // blocking wait on the GUI thread; a stale completion fails the waiters.
    void refreshIfNeeded(RefreshCallback callback);
    QString accessToken() const { return accessToken_; }

    // Stops the loopback wait and aborts in-flight identity replies. Idempotent.
    void close();

    // 05-10 (POLH-02): forward the connection-pool flush to the OAuth HTTP
    // client so a proxy change cannot leave the authenticated pool on the old
    // route. Null-safe before construction finished and after close(),
    // idempotent, and a lifecycle hook only — no proxy policy lives here.
    void clearConnectionCache();

    void setRefreshSenderForTest(RefreshSender sender);

    // Test seam: replace the compiled-in relay URL. Passing an empty string is
    // an explicit switch back to direct mode (replacement semantics), so a
    // tagged CI build with a non-empty WHISPER_PROXY_URL can still exercise the
    // direct branch.
    void setProxyBaseUrlForTest(const QString &raw);

signals:
    void signedInChanged();
    void displayNameChanged();
    void userIdChanged();
    void avatarUrlChanged();
    void loginInFlightChanged();
    void authErrorChanged();

private:
    void handleCallback(const QString &code, const QString &state, quint64 generation);
    void applyTokens(const kick::TokenResponse &tokens);
    void persist();
    void setSignedOut(const QString &error);
    void finishRefresh(quint64 generation, bool ok);
    void setAuthError(const QString &error);

    std::unique_ptr<TokenStore> store_;
    std::unique_ptr<kick::KickAuthClient> client_;
    std::unique_ptr<kick::LoopbackServer> loopback_;
    RefreshSender refreshSender_;
    QTimer loginTimeout_;

    // Relay configuration. raw is the exact compiled/test value; normalized is
    // KickAuth::normalizedProxyBaseUrl(raw) (empty for blank or invalid). A
    // non-empty normalized value selects proxy mode for every OAuth step.
    QString proxyBaseUrlRaw_;
    QString proxyBaseUrl_;

    bool signedIn_ = false;
    QString displayName_;
    qint64 userId_ = 0;
    QString avatarUrl_;
    bool loginInFlight_ = false;
    QString authError_;

    QString accessToken_;
    QString refreshToken_;
    QString scope_;
    qint64 expiresAtMs_ = 0;

    QString pendingState_;
    QString pendingVerifier_;
    quint64 authGeneration_ = 0;

    bool refreshInFlight_ = false;
    quint64 refreshGeneration_ = 0;
    std::vector<RefreshCallback> refreshWaiters_;
};

} // namespace auth
} // namespace whisper
