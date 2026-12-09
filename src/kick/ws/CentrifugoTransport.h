#pragma once

// The negotiated Centrifugo transport (01-03 Task 1): one QWebSocket with
// the Origin header the handshake 403s without, newline-delimited frame
// handling, the "{}" heartbeat answered "{}" from the first connect
// onward, the ~1 MiB incoming-frame guard (T-01-10), and the RawFrameLog
// sink at the byte boundary — both directions pass through it, off by
// default (D-17), redacted when on (D-19).

#include "kick/ws/Transport.h"

#include <QAbstractSocket>
#include <QString>
#include <QTimer>
#include <QUrl>
#include <QWebSocket>

#include <optional>

namespace whisper::kick {

class RawFrameLog;

} // namespace whisper::kick

namespace whisper::kick::ws {

// The connect-reply facts plan 04's timers arm from — as INTEGERS, per
// the armed-from-reply contract (refresh at ttl − kTokenRefreshMarginMs,
// watchdog at ping × kHeartbeatWatchdogFactor; never wall-clock guesses).
struct ConnectInfo {
    qint64 ttlSeconds = 0;
    qint64 pingSeconds = 0;
};

class CentrifugoTransport : public Transport
{
    Q_OBJECT
public:
    // frameLog may be null (tests, or logging globally disabled); the log
    // is owned elsewhere and only ever called.
    explicit CentrifugoTransport(RawFrameLog *frameLog, QObject *parent = nullptr);
    ~CentrifugoTransport() override; // closes the socket (the lifetime rule)

    void open(const QUrl &validatedUrl) override;
    void sendFrame(const QString &frame) override;
    void close() override;

    // ── Newline-delimited command emission (RESEARCH frame shapes) ─────
    void sendConnect(const QString &jwt); // {"id":N,"connect":{"token":"…","name":"js"}}
    // Returns the command id used — the source matches it against the
    // {"id":N,"subscribe":{}} reply that is the connected marker (A4).
    int subscribe(const QString &feed);  // {"id":N,"subscribe":{"channel":"…"}}
    void refresh(const QString &newJwt); // {"id":N,"refresh":{"token":"…"}}

    // The session's client identity, for the log's "conn" record field.
    // Set by the source before open(); empty when unset.
    void setConnectionId(const QString &connectionId);

    // ── The socket-free test seam ──────────────────────────────────────
    // Splits ONE websocket text message on '\n' (never assume one document
    // per frame — Centrifugo is newline-delimited) and routes each line
    // through handleLine.
    void handleFrame(const QString &frame);

    // Pure per-line routing: "{}" is answered "{}" immediately and stamps
    // the heartbeat clock; every other line passes through the RawFrameLog
    // sink (when enabled) and surfaces verbatim via frameReceived; a
    // connect reply additionally surfaces via negotiated().
    void handleLine(const QString &line);

    // Pure: {"id":N,"connect":{…,"ttl":T,"ping":P,…}} → {T, P} as
    // integers (number-or-string — never trust field types). nullopt for
    // every other line, including a connect object missing either field.
    [[nodiscard]] static std::optional<ConnectInfo> parseConnectReply(const QString &line);

    // Pure: {"id":N,"refresh":{…,"ttl":T,…}} → T as an integer
    // (number-or-string, same leniency). nullopt for every other line —
    // the refresh reply carries the NEXT expiry the timer re-arms from.
    [[nodiscard]] static std::optional<qint64> parseRefreshReply(const QString &line);

    // Milliseconds since the last server "{}" heartbeat (0 = never
    // pinged this instance). Plan 04's watchdog consumes this.
    [[nodiscard]] qint64 msSinceLastServerPing() const;

    // ── Plan-04 lifecycle observability (offline tests + --lifecycle-smoke) ──
    // The delay the timer was last armed with, armed-from-reply, integer
    // ms (−1 = not armed). Same shape for the watchdog.
    [[nodiscard]] qint64 armedRefreshDelayMs() const
    {
        return armedRefreshMs_;
    }
    [[nodiscard]] qint64 armedWatchdogDelayMs() const
    {
        return armedWatchdogMs_ > 0 ? armedWatchdogMs_ : -1;
    }
    // How many times the watchdog was (re)armed — every received line
    // proves liveness and re-arms it (including "{}" heartbeats).
    [[nodiscard]] int watchdogArmCount() const
    {
        return watchdogArms_;
    }

    // Dev-harness seam (--lifecycle-smoke only): when > 0, refresh arms
    // from this INJECTED ttl instead of the reply's — logged loudly — so
    // the live refresh round-trip is provable in ~90 s, not 45 minutes.
    void setTtlOverrideSeconds(qint64 ttlSeconds) { ttlOverrideSeconds_ = ttlSeconds; }

signals:
    // ttl/ping carried upward from the connect reply — plan 04 wires the
    // refresh/watchdog timers; this plan only carries them honestly.
    void negotiated(qint64 ttlSeconds, qint64 pingSeconds);

    // Every frame the transport sends, the heartbeat answer included —
    // observable without a socket (tests) and in the RawFrameLog send path.
    void frameSent(const QString &frame);

    // Plan 04: the refresh timer (armed at ttl − margin from the reply)
    // fired — the source fetches a fresh guest JWT for the SAME uuid and
    // sends it as the refresh frame. Failure degrades to a full reconnect.
    void refreshDue();

    // A refresh REPLY arrived; its ttl re-arms the next refresh (the reply
    // carries the next expiry). ttlSeconds is that reply's ttl.
    void refreshed(qint64 ttlSeconds);

private slots:
    void onSocketConnected();
    void onSocketTextMessageReceived(const QString &frame);
    void onSocketDisconnected();
    void onSocketError(QAbstractSocket::SocketError error);
    void onWatchdogExpired();

private:
    // RawFrameLog sink (send side) + socket send + frameSent — one choke
    // point so no send path can ever bypass the sink.
    void emitFrame(const QString &frame);

    // ── Plan-04 lifecycle machinery ─────────────────────────────────────
    // Arm the refresh timer from a reply's ttl (connect or refresh — the
    // override, when set, wins and logs loudly). Bounds-checked: a
    // hostile/garbage ttl can never wedge or flood the session.
    void armRefresh(qint64 replyTtlSeconds);
    // Re-arm the watchdog: every received line proves liveness. No-op
    // until a connect reply has supplied a sane ping interval.
    void armWatchdog();

    QWebSocket socket_;
    RawFrameLog *frameLog_ = nullptr;
    QString connectionId_;
    int nextCommandId_ = 1; // monotonically increasing Centrifugo frame id
    qint64 lastServerPingMs_ = 0;
    qint64 ttlOverrideSeconds_ = 0; // --lifecycle-smoke dev seam (0 = off)

    // Single-shot, armed-from-reply (the CONN-02 precision contract):
    // refresh at (ttl − margin), watchdog at (ping × 1.5) re-armed on
    // every received line.
    QTimer refreshTimer_;
    QTimer watchdogTimer_;
    qint64 armedRefreshMs_ = -1;  // −1 = not armed
    qint64 armedWatchdogMs_ = 0;  // 0 = not armed (garbage ping never arms)
    int watchdogArms_ = 0;

    // T-01-10: chat frames are a few KB; 1 MiB is a generous backstop —
    // an oversized or malicious frame cannot exhaust memory.
    static constexpr qint64 kMaxIncomingMessageBytes = 1024 * 1024;
};

} // namespace whisper::kick::ws
