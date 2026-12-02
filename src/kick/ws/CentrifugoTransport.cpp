#include "kick/ws/CentrifugoTransport.h"

#include "kick/KickTypes.h"
#include "kick/RawFrameLog.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkRequest>

#include <optional>

namespace whisper::kick::ws {

namespace {

// D-12: the honest User-Agent on the handshake too — the same discipline
// as KickRest (a block against it is recorded evidence, never a problem
// to engineer around). Never a browser impersonation string.
QByteArray userAgent()
{
    return "Whisper/" + QCoreApplication::applicationVersion().toUtf8();
}

// Number-or-string integer extraction — never trust field types.
std::optional<qint64> jsonInt(const QJsonObject &object, const char *key)
{
    const QJsonValue value = object.value(QLatin1String(key));
    if (value.isDouble()) {
        return static_cast<qint64>(value.toDouble());
    }
    if (value.isString()) {
        bool ok = false;
        const qint64 parsed = value.toString().toLongLong(&ok);
        if (ok) {
            return parsed;
        }
    }
    return std::nullopt;
}

} // namespace

CentrifugoTransport::CentrifugoTransport(RawFrameLog *frameLog, QObject *parent)
    : Transport(parent)
    , frameLog_(frameLog)
{
    // T-01-10: the frame-size guard before any open — an oversized or
    // malicious frame cannot exhaust memory; chat frames are a few KB.
    socket_.setMaxAllowedIncomingMessageSize(kMaxIncomingMessageBytes);

    // Plan-04 lifecycle timers, single-shot by design: armed from the
    // replies that own their facts, re-armed per event, never constants.
    refreshTimer_.setSingleShot(true);
    watchdogTimer_.setSingleShot(true);
    QObject::connect(&refreshTimer_, &QTimer::timeout, this,
                     [this] { Q_EMIT refreshDue(); });
    QObject::connect(&watchdogTimer_, &QTimer::timeout, this,
                     &CentrifugoTransport::onWatchdogExpired);

    QObject::connect(&socket_, &QWebSocket::connected, this,
                     &CentrifugoTransport::onSocketConnected);
    QObject::connect(&socket_, &QWebSocket::textMessageReceived, this,
                     &CentrifugoTransport::onSocketTextMessageReceived);
    QObject::connect(&socket_, &QWebSocket::disconnected, this,
                     &CentrifugoTransport::onSocketDisconnected);
    QObject::connect(&socket_, &QWebSocket::errorOccurred, this,
                     &CentrifugoTransport::onSocketError);
}

CentrifugoTransport::~CentrifugoTransport()
{
    // The lifetime rule (the WebSocketPool handle discipline): destroying
    // the transport closes the underlying connection — the rule that
    // kills shutdown races (Pitfall 6). Timers die with it, unarmed.
    refreshTimer_.stop();
    watchdogTimer_.stop();
    socket_.close();
}

void CentrifugoTransport::open(const QUrl &validatedUrl)
{
    assertGuiThread();
    // T-01-08: defense at the point of use. The descriptor answer arrived
    // over HTTPS from a hardcoded host, but the URL itself is untrusted
    // input — no socket opens before this passes.
    if (!validateWssUrl(validatedUrl)) {
        Q_EMIT errorOccurred(QStringLiteral("rejected descriptor wss url: ")
                             + validatedUrl.toString());
        return;
    }
    QNetworkRequest request(validatedUrl);
    // The handshake is refused with 403 for any other Origin
    // (ARCHITECTURE.md:329) — the one header that makes this a Kick client.
    request.setRawHeader(QByteArrayLiteral("Origin"), QByteArrayLiteral("https://kick.com"));
    request.setRawHeader(QByteArrayLiteral("User-Agent"), userAgent());
    socket_.open(request);
}

void CentrifugoTransport::sendFrame(const QString &frame)
{
    assertGuiThread();
    // One JSON object per line — a trailing newline keeps a single
    // command framed exactly like a line in a multi-command frame.
    emitFrame(frame.endsWith(QLatin1Char('\n')) ? frame : frame + QLatin1Char('\n'));
}

void CentrifugoTransport::close()
{
    assertGuiThread();
    // A hand-closed session owes no further lifecycle events — the timers
    // die here with the socket.
    refreshTimer_.stop();
    watchdogTimer_.stop();
    socket_.close();
}

void CentrifugoTransport::sendConnect(const QString &jwt)
{
    assertGuiThread();
    // The wire shape verbatim (ARCHITECTURE.md:330): connect carrying the
    // guest JWT, the client name "js". QJsonDocument builds the frame —
    // the JWT is a server-issued OPAQUE string (never parsed, so never
    // assumed free of quotes/backslashes/control chars), and builder
    // escaping is guaranteed-correct by construction. Well-formed bytes
    // out, always (the wire discipline mirror of lenient parsing in).
    const QJsonObject frame{
        {QStringLiteral("id"), nextCommandId_++},
        {QStringLiteral("connect"), QJsonObject{
            {QStringLiteral("token"), jwt},
            {QStringLiteral("name"), QStringLiteral("js")},
        }},
    };
    sendFrame(QString::fromUtf8(QJsonDocument(frame).toJson(QJsonDocument::Compact)));
}

int CentrifugoTransport::subscribe(const QString &feed)
{
    assertGuiThread();
    const int id = nextCommandId_++;
    // Same builder discipline as sendConnect: never interpolate a string
    // into raw JSON — the feed name is app-built today, but the frame
    // stays correct by construction regardless.
    const QJsonObject frame{
        {QStringLiteral("id"), id},
        {QStringLiteral("subscribe"), QJsonObject{
            {QStringLiteral("channel"), feed},
        }},
    };
    sendFrame(QString::fromUtf8(QJsonDocument(frame).toJson(QJsonDocument::Compact)));
    return id;
}

void CentrifugoTransport::refresh(const QString &newJwt)
{
    assertGuiThread();
    // The refresh frame carries the NEXT opaque token — builder escaping
    // guaranteed, exactly like the connect frame it mirrors.
    const QJsonObject frame{
        {QStringLiteral("id"), nextCommandId_++},
        {QStringLiteral("refresh"), QJsonObject{
            {QStringLiteral("token"), newJwt},
        }},
    };
    sendFrame(QString::fromUtf8(QJsonDocument(frame).toJson(QJsonDocument::Compact)));
}

void CentrifugoTransport::setConnectionId(const QString &connectionId)
{
    assertGuiThread();
    connectionId_ = connectionId;
}

void CentrifugoTransport::handleFrame(const QString &frame)
{
    assertGuiThread();
    // Never assume one document per frame — Centrifugo is
    // newline-delimited; split and route each line.
    const QStringList lines = frame.split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        handleLine(line);
    }
}

void CentrifugoTransport::handleLine(const QString &line)
{
    assertGuiThread();
    const QString trimmed = line.trimmed();
    if (trimmed.isEmpty()) {
        return; // split artifacts: leading/trailing newline fragments
    }
    // ANY received line proves the server is alive — the watchdog
    // re-arms here, before any branch can return (Pitfall 3: the morning-
    // dead app is a session silent past interval × 1.5).
    armWatchdog();
    if (trimmed == QStringLiteral("{}")) {
        // The server heartbeat: answered "{}" from the first connect
        // onward, or the server drops the session within ~a minute.
        lastServerPingMs_ = QDateTime::currentMSecsSinceEpoch();
        // Recv side of the sink BEFORE the early return — the heartbeat
        // is a frame too: the corpus must carry the server's liveness
        // evidence (the only timing signal during silence), not just our
        // answers to it. Both directions pass through the log.
        if (frameLog_ != nullptr) {
            frameLog_->write(RawFrameLog::Direction::Recv, connectionId_, trimmed);
        }
        emitFrame(QStringLiteral("{}"));
        return;
    }
    if (const auto connectInfo = parseConnectReply(trimmed)) {
        // The reply owns the facts: refresh arms at (ttl − margin) and
        // the watchdog interval at (ping × 1.5), integers, from HERE.
        armRefresh(connectInfo->ttlSeconds);
        armedWatchdogMs_ = watchdogTimeoutMs(connectInfo->pingSeconds);
        if (armedWatchdogMs_ <= 0 || armedWatchdogMs_ > kMaxArmableTimerMs) {
            // Same bounds contract as armRefresh (kMaxArmableTimerMs): the
            // answer is untrusted input — a garbage/huge ping never reaches
            // the truncating qint64→int timer cast; it simply doesn't arm.
            qWarning().noquote() << "kick: negotiated ping interval"
                                  << connectInfo->pingSeconds
                                  << "s is unusable — watchdog not armed";
            armedWatchdogMs_ = 0; // armWatchdog() then no-ops
        } else {
            armWatchdog(); // the reply line itself proves liveness
        }
        Q_EMIT negotiated(connectInfo->ttlSeconds, connectInfo->pingSeconds);
    } else if (const auto refreshTtl = parseRefreshReply(trimmed)) {
        // The refresh reply carries the NEXT expiry — the timer re-arms
        // from it, never from the original connect ttl.
        armRefresh(*refreshTtl);
        Q_EMIT refreshed(*refreshTtl);
    }
    // Recv side of the sink — both directions pass through the log at the
    // transport boundary (the send side lives in emitFrame).
    if (frameLog_ != nullptr) {
        frameLog_->write(RawFrameLog::Direction::Recv, connectionId_, trimmed);
    }
    // The transport MOVES frames: verbatim upward, parsing is the
    // source's job, never here.
    Q_EMIT frameReceived(trimmed);
}

void CentrifugoTransport::armRefresh(qint64 replyTtlSeconds)
{
    // Never trust reply integers: a non-positive ttl arms nothing (the
    // server owns expiry; a garbage field cannot force a refresh flood),
    // and a beyond-a-day delay is refused, not clamped.
    if (replyTtlSeconds <= 0) {
        armedRefreshMs_ = -1;
        refreshTimer_.stop();
        qWarning().noquote() << "kick: connect/refresh reply carried ttl"
                              << replyTtlSeconds << "s — refresh not armed";
        return;
    }
    // The --lifecycle-smoke dev seam: the injected ttl wins, loudly —
    // this is the ONLY override of an armed-from-reply fact, and it
    // exists solely to prove the refresh round-trip in ~90 s.
    const qint64 ttlSeconds =
        ttlOverrideSeconds_ > 0 ? ttlOverrideSeconds_ : replyTtlSeconds;
    const qint64 delayMs = nextRefreshDelayMs(ttlSeconds);
    if (delayMs > kMaxArmableTimerMs) {
        armedRefreshMs_ = -1;
        refreshTimer_.stop();
        qWarning().noquote()
            << "kick: refresh delay" << delayMs << "ms out of bounds — not armed";
        return;
    }
    // delayMs 0 is legitimate (a short ttl sits inside the margin): the
    // timer arms at once and fires on the next event-loop pass.
    armedRefreshMs_ = delayMs;
    if (ttlOverrideSeconds_ > 0) {
        qWarning().noquote()
            << "lifecycle-smoke: injected ttl override active — refresh armed at"
            << delayMs << "ms (reply ttl =" << replyTtlSeconds << "s)";
    }
    refreshTimer_.start(static_cast<int>(delayMs));
}

void CentrifugoTransport::armWatchdog()
{
    if (armedWatchdogMs_ <= 0) {
        return; // not negotiated yet, or the reply's ping was garbage
    }
    ++watchdogArms_;
    watchdogTimer_.start(static_cast<int>(armedWatchdogMs_));
}

void CentrifugoTransport::onWatchdogExpired()
{
    // Silent death: no frame (heartbeat or otherwise) arrived within
    // interval × 1.5. Close with a RECONNECT-band code the source
    // classifies like any other drop — the session reconnects, never a
    // morning-dead app (Pitfall 3).
    refreshTimer_.stop();
    watchdogTimer_.stop();
    Q_EMIT closed(kWatchdogCloseCode,
                  QStringLiteral("watchdog: server silent past interval x 1.5"));
}

std::optional<ConnectInfo> CentrifugoTransport::parseConnectReply(const QString &line)
{
    const auto doc = QJsonDocument::fromJson(line.toUtf8());
    if (!doc.isObject()) {
        return std::nullopt;
    }
    const QJsonObject connect = doc.object().value(QStringLiteral("connect")).toObject();
    if (connect.isEmpty()) {
        return std::nullopt;
    }
    const auto ttl = jsonInt(connect, "ttl");
    const auto ping = jsonInt(connect, "ping");
    if (!ttl.has_value() || !ping.has_value()) {
        return std::nullopt;
    }
    return ConnectInfo{*ttl, *ping};
}

std::optional<qint64> CentrifugoTransport::parseRefreshReply(const QString &line)
{
    const auto doc = QJsonDocument::fromJson(line.toUtf8());
    if (!doc.isObject()) {
        return std::nullopt;
    }
    const QJsonObject refresh = doc.object().value(QStringLiteral("refresh")).toObject();
    if (refresh.isEmpty()) {
        return std::nullopt;
    }
    const auto ttl = jsonInt(refresh, "ttl");
    if (!ttl.has_value()) {
        return std::nullopt;
    }
    return *ttl;
}

qint64 CentrifugoTransport::msSinceLastServerPing() const
{
    if (lastServerPingMs_ == 0) {
        return -1; // never pinged this instance — the watchdog's baseline
    }
    return QDateTime::currentMSecsSinceEpoch() - lastServerPingMs_;
}

void CentrifugoTransport::onSocketConnected()
{
    assertGuiThread();
    // Socket-level open only — the channel's connected marker is the
    // chatrooms.{id}.v2 subscribe reply, an ordinary frame the source
    // parses (assumption A4).
    Q_EMIT connected();
}

void CentrifugoTransport::onSocketTextMessageReceived(const QString &frame)
{
    assertGuiThread();
    handleFrame(frame);
}

void CentrifugoTransport::onSocketDisconnected()
{
    assertGuiThread();
    // The close CODE always travels upward: 3000-3499 / 4000-4499 →
    // backoff, 3500-3999 / 4500-4999 → terminal — the source decides.
    Q_EMIT closed(static_cast<int>(socket_.closeCode()), socket_.closeReason());
}

void CentrifugoTransport::onSocketError(QAbstractSocket::SocketError error)
{
    assertGuiThread();
    Q_EMIT errorOccurred(QString::number(static_cast<int>(error)) + QStringLiteral(": ")
                        + socket_.errorString());
}

void CentrifugoTransport::emitFrame(const QString &frame)
{
    // One choke point for every outgoing frame: RawFrameLog send side
    // (redacted when enabled), the socket send, and the frameSent
    // observable — no send path can bypass the sink.
    if (frameLog_ != nullptr) {
        frameLog_->write(RawFrameLog::Direction::Send, connectionId_, frame);
    }
    if (socket_.isValid()) {
        socket_.sendTextMessage(frame);
    }
    Q_EMIT frameSent(frame);
}

} // namespace whisper::kick::ws
