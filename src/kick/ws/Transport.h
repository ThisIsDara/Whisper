#pragma once

// The transport seam (01-03 Task 1): ONE validated socket, newline-
// delimited Centrifugo frames, everything handed upward as signals. The
// analog discipline is chatterino2's WebSocketPool (narrow listener
// interface, close-context handed upward, the handle owns closing) with
// pajlada listeners swapped for Qt signals per the PATTERNS adaptation.

#include <QCoreApplication>
#include <QObject>
#include <QString>
#include <QThread>
#include <QUrl>

namespace whisper::kick::ws {

// Every Centrifugo line the source could ever need crosses this seam:
// the close CODE always travels upward (twitch-eventsub-ws threads its
// reconnect URL the same way) — that is what lets plan 04's source pick
// backoff vs terminal policy from the code, never from a stringly guess.
// Implementations own their socket and close on destruction — the
// lifetime rule that kills shutdown races (Pitfall 6).
class Transport : public QObject
{
    Q_OBJECT
public:
    explicit Transport(QObject *parent = nullptr)
        : QObject(parent)
    {
    }

    ~Transport() override = default;

    Transport(const Transport &) = delete;
    Transport &operator=(const Transport &) = delete;

    // The URL must already have passed validateWssUrl at the caller — and
    // implementations re-check it here (T-01-08: defense at the point of
    // use; the descriptor answer is untrusted input even over HTTPS).
    virtual void open(const QUrl &validatedUrl) = 0;

    // Sends one newline-terminated Centrifugo command frame.
    virtual void sendFrame(const QString &frame) = 0;

    virtual void close() = 0;

signals:
    // Socket-level open — NOT the channel-connected marker. The marker is
    // the chatrooms.{id}.v2 subscribe reply (assumption A4), which
    // surfaces as an ordinary frameReceived line the source parses.
    void connected();

    // One non-heartbeat Centrifugo line, verbatim. The transport MOVES
    // frames; decoding/parsing upward is the source's job.
    void frameReceived(const QString &line);

    // Centrifugo close semantics: 3000-3499 / 4000-4499 → reconnect with
    // backoff; 3500-3999 / 4500-4999 → terminal (fresh identity, minutes
    // scale). The policy lives in the source — the code only REPORTS here.
    void closed(int closeCode, const QString &reason);

    void errorOccurred(const QString &detail);

protected:
    // Whisper's realtime stack lives on the GUI thread (single QWebSocket,
    // no worker threads — the hot-reload-safe architecture). Cheap
    // insurance, not threading machinery: cross-thread misuse becomes an
    // instant debug assert instead of a shutdown race.
    void assertGuiThread() const
    {
        Q_ASSERT(QThread::currentThread() == QCoreApplication::instance()->thread());
    }
};

} // namespace whisper::kick::ws
