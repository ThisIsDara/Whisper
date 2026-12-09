#include "auth/AuthController.h"

#include "KickCredentials.h"
#include "kick/KickAuthClient.h"
#include "kick/LoopbackServer.h"

#include <QDateTime>
#include <QDesktopServices>
#include <QJSEngine>
#include <QQmlEngine>
#include <QUrl>

#include <algorithm>
#include <limits>

#include "kick/KickTypes.h"

namespace whisper::auth {

namespace {

// The registered redirect is exactly this URI; the port is never chosen
// dynamically (RESEARCH Pattern 1: a different port cannot match the
// registration).
constexpr quint16 kLoopbackPort = 8931;
constexpr auto kRedirectUri = "http://127.0.0.1:8931/";
constexpr int kLoginTimeoutMs = 180'000;

const QString kPortInUseCopy =
    QStringLiteral("Port 8931 is already in use by another program. Close it and try again.");

AuthController *g_instance = nullptr;

} // namespace

AuthController::AuthController(QObject *parent)
    : AuthController(std::make_unique<TokenStore>(), std::make_unique<kick::KickAuthClient>(),
                     parent)
{
}

AuthController::AuthController(std::unique_ptr<TokenStore> store,
                               std::unique_ptr<kick::KickAuthClient> client, QObject *parent)
    : QObject(parent)
    , store_(std::move(store))
    , client_(std::move(client))
{
    proxyBaseUrlRaw_ = kick::proxyBaseUrl();
    proxyBaseUrl_ = kick::KickAuth::normalizedProxyBaseUrl(proxyBaseUrlRaw_);
    loginTimeout_.setSingleShot(true);
    connect(&loginTimeout_, &QTimer::timeout, this, [this] {
        if (!loginInFlight_) {
            return;
        }
        cancelLogin();
        setAuthError(QStringLiteral("Sign-in timed out. Try again."));
    });
}

AuthController::~AuthController()
{
    close();
}

AuthController *AuthController::instance()
{
    if (!g_instance) {
        g_instance = new AuthController(); // parentless: shared with the QML engine
        QObject::connect(g_instance, &QObject::destroyed, [] { g_instance = nullptr; });
    }
    return g_instance;
}

AuthController *AuthController::create(QQmlEngine *qmlEngine, QJSEngine *jsEngine)
{
    Q_UNUSED(qmlEngine)
    Q_UNUSED(jsEngine)
    return instance();
}

void AuthController::destroyInstance()
{
    if (g_instance) {
        delete g_instance;
        g_instance = nullptr;
    }
}

void AuthController::setRefreshSenderForTest(RefreshSender sender)
{
    refreshSender_ = std::move(sender);
}

void AuthController::setProxyBaseUrlForTest(const QString &raw)
{
    proxyBaseUrlRaw_ = raw;
    proxyBaseUrl_ = kick::KickAuth::normalizedProxyBaseUrl(raw);
}

void AuthController::setAuthError(const QString &error)
{
    if (authError_ == error) {
        return;
    }
    authError_ = error;
    emit authErrorChanged();
}

void AuthController::restore()
{
    if (!store_) {
        return;
    }
    const std::optional<TokenSet> stored = store_->load();
    if (!stored) {
        setSignedOut(QString());
        return;
    }

    accessToken_ = stored->accessToken;
    refreshToken_ = stored->refreshToken;
    scope_ = stored->scope;
    expiresAtMs_ = stored->expiresAtMs;
    userId_ = stored->userId;
    displayName_ = stored->name;
    avatarUrl_ = stored->avatar;
    emit displayNameChanged();
    emit userIdChanged();
    emit avatarUrlChanged();
    if (!signedIn_) {
        signedIn_ = true;
        emit signedInChanged();
    }

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (expiresAtMs_ - now <= kick::kTokenRefreshMarginMs) {
        const quint64 generation = authGeneration_;
        QTimer::singleShot(0, this, [this, generation] {
            if (generation == authGeneration_ && signedIn_) {
                refreshIfNeeded([](bool) {});
            }
        });
    }
}

void AuthController::beginLogin()
{
    if (loginInFlight_) {
        return;
    }
    setAuthError(QString());

    const bool proxyMode = !proxyBaseUrl_.isEmpty();
    if (!proxyMode && !proxyBaseUrlRaw_.trimmed().isEmpty()) {
        // A raw value was supplied but normalization rejected it: fail fast
        // without opening a browser or a listener.
        setAuthError(QStringLiteral(
            "Kick sign-in is misconfigured: WHISPER_PROXY_URL is not a valid "
            "http(s) base URL."));
        return;
    }

    if (!proxyMode) {
        const QString clientId = kick::clientId();
        const QString clientSecret = kick::clientSecret();
        if (clientId.isEmpty() || clientSecret.isEmpty()) {
            setAuthError(QStringLiteral(
                "Kick sign-in is not configured: set WHISPER_KICK_CLIENT_ID and "
                "WHISPER_KICK_CLIENT_SECRET, or set WHISPER_PROXY_URL to use a relay, "
                "then rebuild."));
            return;
        }
    }

    // A new sign-in supersedes whatever session was there: settle any
    // in-flight refresh as failed (its completion is dropped by the
    // generation guard) so no waiter is stranded and a later refresh can
    // still be issued.
    if (refreshInFlight_) {
        finishRefresh(refreshGeneration_, false);
    }

    ++authGeneration_;
    const quint64 generation = authGeneration_;
    pendingState_ = kick::KickAuth::generateVerifier();
    pendingVerifier_ = kick::KickAuth::generateVerifier();

    if (loopback_) {
        loopback_->stop();
        loopback_.reset();
    }
    loopback_ = std::make_unique<kick::LoopbackServer>(kLoopbackPort);
    connect(loopback_.get(), &kick::LoopbackServer::callbackReceived, this,
            [this, generation](const QString &code, const QString &state) {
                handleCallback(code, state, generation);
            });
    connect(loopback_.get(), &kick::LoopbackServer::failed, this,
            [this, generation](kick::LoopbackFailure failure) {
                if (generation != authGeneration_) {
                    return;
                }
                setAuthError(failure == kick::LoopbackFailure::PortInUse
                                 ? kPortInUseCopy
                                 : QStringLiteral(
                                       "The local sign-in listener could not start. Try again."));
                if (loginInFlight_) {
                    loginInFlight_ = false;
                    emit loginInFlightChanged();
                }
            });

    // Bind BEFORE opening the browser: a busy port must fail loudly and the
    // browser must never be told to redirect to a listener we do not own.
    if (!loopback_->start()) {
        if (loopback_) {
            loopback_->stop();
        }
        loopback_.reset();
        if (loginInFlight_) {
            loginInFlight_ = false;
            emit loginInFlightChanged();
        }
        return;
    }

    loginInFlight_ = true;
    emit loginInFlightChanged();
    loginTimeout_.start(kLoginTimeoutMs);

    const QUrl authorizeUrl =
        proxyMode
            ? kick::KickAuth::buildProxyAuthorizeUrl(
                  proxyBaseUrl_, QString::fromLatin1(kRedirectUri),
                  kick::KickAuth::defaultScope(), pendingState_,
                  kick::KickAuth::challengeFor(pendingVerifier_))
            : kick::KickAuth::buildAuthorizeUrl(
                  kick::clientId(), QString::fromLatin1(kRedirectUri),
                  kick::KickAuth::defaultScope(), pendingState_,
                  kick::KickAuth::challengeFor(pendingVerifier_));
    QDesktopServices::openUrl(authorizeUrl);
}

void AuthController::cancelLogin()
{
    const quint64 refreshGeneration = refreshGeneration_;
    ++authGeneration_;
    loginTimeout_.stop();
    if (loopback_) {
        loopback_->stop();
        loopback_.reset();
    }
    pendingState_.clear();
    pendingVerifier_.clear();
    if (loginInFlight_) {
        loginInFlight_ = false;
        emit loginInFlightChanged();
    }
    finishRefresh(refreshGeneration, false);
}

void AuthController::signOut()
{
    const quint64 refreshGeneration = refreshGeneration_;
    ++authGeneration_;
    loginTimeout_.stop();
    if (loopback_) {
        loopback_->stop();
        loopback_.reset();
    }
    pendingState_.clear();
    pendingVerifier_.clear();
    if (loginInFlight_) {
        loginInFlight_ = false;
        emit loginInFlightChanged();
    }

    // T-04-08: revoke server-side, then erase the at-rest blob, then return
    // the UI to signed out. Late completions cannot resurrect the session
    // because the generation moved.
    if (client_) {
        if (!accessToken_.isEmpty()) {
            client_->revoke(accessToken_, QStringLiteral("access_token"));
        }
        if (!refreshToken_.isEmpty()) {
            client_->revoke(refreshToken_, QStringLiteral("refresh_token"));
        }
    }
    if (store_) {
        store_->clear();
    }
    setSignedOut(QString());
    // Settle only the generation that owned the request, after callers can
    // observe the signed-out state.
    finishRefresh(refreshGeneration, false);
}

void AuthController::close()
{
    ++authGeneration_;
    loginTimeout_.stop();
    if (loopback_) {
        loopback_->stop();
        loopback_.reset();
    }
    pendingState_.clear();
    pendingVerifier_.clear();
    refreshWaiters_.clear();
    refreshInFlight_ = false;
    refreshGeneration_ = 0;
    if (client_) {
        client_->close();
    }
}

void AuthController::clearConnectionCache()
{
    if (client_ != nullptr) {
        client_->clearConnectionCache();
    }
}

void AuthController::handleCallback(const QString &code, const QString &state,
                                    quint64 generation)
{
    if (generation != authGeneration_) {
        return;
    }
    loginTimeout_.stop();

    if (state != pendingState_) {
        // T-04-01: a callback whose state does not match this attempt is
        // rejected outright; the attempt is abandoned, not retried.
        ++authGeneration_;
        if (loopback_) {
            loopback_->stop();
        }
        loginInFlight_ = false;
        emit loginInFlightChanged();
        pendingState_.clear();
        pendingVerifier_.clear();
        setAuthError(QStringLiteral(
            "The sign-in response did not match this request. Try again."));
        return;
    }

    const QString verifier = pendingVerifier_;
    pendingVerifier_.clear();
    pendingState_.clear(); // single-use

    if (!client_) {
        setSignedOut(QStringLiteral("Sign-in is unavailable in this build."));
        return;
    }

    auto done = [this, generation](std::optional<kick::TokenResponse> tokens) {
        if (generation != authGeneration_) {
            return;
        }
        if (!tokens) {
            setSignedOut(QStringLiteral("Kick rejected the sign-in request. Try again."));
            return;
        }
        applyTokens(*tokens);
        const QString token = accessToken_;
        client_->fetchSelfProfile(
            token, [this, generation](std::optional<kick::UserProfile> profile) {
                if (generation != authGeneration_) {
                    return;
                }
                if (!profile) {
                    setSignedOut(QStringLiteral(
                        "Signed in, but your Kick profile could not be read. Try again."));
                    return;
                }
                userId_ = profile->userId;
                displayName_ = profile->name;
                avatarUrl_ = profile->avatarUrl;
                emit userIdChanged();
                emit displayNameChanged();
                emit avatarUrlChanged();
                persist();
                if (loginInFlight_) {
                    loginInFlight_ = false;
                    emit loginInFlightChanged();
                }
                if (!signedIn_) {
                    signedIn_ = true;
                    emit signedInChanged();
                }
            });
    };

    const QString redirectUri = QString::fromLatin1(kRedirectUri);
    if (!proxyBaseUrl_.isEmpty()) {
        const QByteArray body =
            kick::KickAuth::buildProxyCodeExchangeBody(code, redirectUri, verifier);
        client_->exchangeCodeAt(kick::KickAuth::proxyTokenEndpoint(proxyBaseUrl_),
                                QByteArrayLiteral("application/json"), body,
                                std::move(done));
    } else {
        const QByteArray body = kick::KickAuth::buildCodeExchangeBody(
            code, kick::clientId(), kick::clientSecret(), redirectUri, verifier);
        client_->exchangeCode(body, std::move(done));
    }
}

void AuthController::applyTokens(const kick::TokenResponse &tokens)
{
    accessToken_ = tokens.accessToken;
    if (!tokens.refreshToken.isEmpty()) {
        refreshToken_ = tokens.refreshToken;
    }
    if (!tokens.scope.isEmpty()) {
        scope_ = tokens.scope;
    }
    if (tokens.expiresInSeconds > 0) {
        // Saturate before multiplying: a hostile/garbled expiry must not
        // signed-overflow qint64 into the past.
        constexpr qint64 kMaxExpirySeconds =
            std::numeric_limits<qint64>::max() / 1000;
        const qint64 seconds = std::min(tokens.expiresInSeconds, kMaxExpirySeconds);
        expiresAtMs_ = QDateTime::currentMSecsSinceEpoch() + seconds * 1000;
    }
}

void AuthController::persist()
{
    if (!store_) {
        return;
    }
    TokenSet tokens;
    tokens.accessToken = accessToken_;
    tokens.refreshToken = refreshToken_;
    tokens.expiresAtMs = expiresAtMs_;
    tokens.scope = scope_;
    tokens.userId = userId_;
    tokens.name = displayName_;
    tokens.avatar = avatarUrl_;
    if (!store_->save(tokens)) {
        setAuthError(QStringLiteral(
            "Signed in, but the session could not be saved; you will need to sign in "
            "again next launch."));
    }
}

void AuthController::setSignedOut(const QString &error)
{
    accessToken_.clear();
    refreshToken_.clear();
    scope_.clear();
    expiresAtMs_ = 0;
    userId_ = 0;
    displayName_.clear();
    avatarUrl_.clear();
    if (loginInFlight_) {
        loginInFlight_ = false;
        emit loginInFlightChanged();
    }
    if (signedIn_) {
        signedIn_ = false;
        emit signedInChanged();
    }
    emit displayNameChanged();
    emit userIdChanged();
    emit avatarUrlChanged();
    setAuthError(error);
}

void AuthController::refreshIfNeeded(RefreshCallback callback)
{
    if (!signedIn_ || refreshToken_.isEmpty()) {
        if (callback) {
            callback(false);
        }
        return;
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (expiresAtMs_ - now > kick::kTokenRefreshMarginMs) {
        if (callback) {
            callback(true);
        }
        return;
    }

    if (callback) {
        refreshWaiters_.push_back(std::move(callback));
    }
    if (refreshInFlight_) {
        return; // join the in-flight refresh
    }

    refreshInFlight_ = true;
    const quint64 generation = authGeneration_;
    refreshGeneration_ = generation;
    if (!refreshSender_ && !client_) {
        finishRefresh(generation, false);
        return;
    }
    const bool proxyMode = !proxyBaseUrl_.isEmpty();
    const QByteArray body =
        proxyMode ? kick::KickAuth::buildProxyRefreshBody(refreshToken_)
                  : kick::KickAuth::buildRefreshBody(refreshToken_, kick::clientId(),
                                                     kick::clientSecret());

    auto done = [this, generation](std::optional<kick::TokenResponse> result) {
        if (!refreshInFlight_ || generation != authGeneration_
            || generation != refreshGeneration_) {
            return; // stale or duplicate completion owns no current waiters
        }
        if (!result) {
            // Exactly one sign-out, with an explicit prompt (T-04-06).
            ++authGeneration_;
            setSignedOut(QStringLiteral("Your Kick session expired. Sign in again."));
            finishRefresh(generation, false);
            return;
        }
        applyTokens(*result);
        persist();
        finishRefresh(generation, true);
    };

    if (refreshSender_) {
        refreshSender_(body, std::move(done));
    } else if (proxyMode) {
        client_->refreshTokenAt(kick::KickAuth::proxyRefreshEndpoint(proxyBaseUrl_),
                                QByteArrayLiteral("application/json"), body,
                                std::move(done));
    } else {
        client_->refreshToken(body, std::move(done));
    }
}

void AuthController::finishRefresh(quint64 generation, bool ok)
{
    if (!refreshInFlight_ || refreshGeneration_ != generation) {
        return;
    }
    refreshInFlight_ = false;
    refreshGeneration_ = 0;
    std::vector<RefreshCallback> waiters;
    waiters.swap(refreshWaiters_);
    for (const RefreshCallback &callback : waiters) {
        if (callback) {
            callback(ok);
        }
    }
}

} // namespace whisper::auth
