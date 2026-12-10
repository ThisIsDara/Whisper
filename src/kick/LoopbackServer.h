#pragma once

#include <QByteArray>
#include <QHash>
#include <QMetaType>
#include <QObject>
#include <QString>
#include <QTcpServer>

class QTcpSocket;

namespace whisper::kick {

enum class LoopbackFailure {
    PortInUse,
    SocketError,
};

// The RFC 8252 loopback receiver: a ~one-request HTTP server on
// 127.0.0.1:<port> that accepts EXACTLY `GET /?code=…&state=…`, answers with
// a fixed script-free page, and closes itself (one-shot).
//
// T-04-03: a browser requests /favicon.ico unprompted, so every request that
// is not the code+state callback is ignored — the listener keeps waiting
// rather than treating it as an error. Nothing from the request is ever
// echoed back or logged.
class LoopbackServer : public QObject
{
    Q_OBJECT

public:
    // Pass 0 for an ephemeral port (tests); production binds 8931.
    explicit LoopbackServer(quint16 port, QObject *parent = nullptr);
    ~LoopbackServer() override;

    LoopbackServer(const LoopbackServer &) = delete;
    LoopbackServer &operator=(const LoopbackServer &) = delete;

    // Binds before anything else happens in the login flow. Returns false and
    // emits failed(PortInUse) when the port is taken — never silently picks
    // another port, because the registered redirect names this exact one.
    bool start();
    void stop();

    quint16 port() const { return port_; }

signals:
    void callbackReceived(const QString &code, const QString &state);
    void failed(whisper::kick::LoopbackFailure failure);

private:
    void handleConnection(QTcpSocket *socket);
    void processRequest(QTcpSocket *socket, const QByteArray &request);

    QTcpServer server_;
    quint16 port_;
    QHash<QTcpSocket *, QByteArray> pending_;
};

} // namespace whisper::kick

Q_DECLARE_METATYPE(whisper::kick::LoopbackFailure)
