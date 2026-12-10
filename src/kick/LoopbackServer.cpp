#include "kick/LoopbackServer.h"

#include <QHostAddress>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>

namespace whisper::kick {

namespace {

constexpr int kMaxRequestBytes = 16 * 1024;

// On rejection the peer's already-queued bytes are discarded (never retained)
// so closing does not make the kernel reset the connection and lose the 413.
// Bounded so a firehose peer cannot keep this handler spinning.
constexpr qint64 kMaxDiscardBytes = 1024 * 1024;

// Fixed, script-free page. Nothing from the request is reflected.
QByteArray successPage()
{
    return QByteArrayLiteral(
        "<!doctype html><meta charset=\"utf-8\"><title>Whisper</title>"
        "<p>You can close this window and return to Whisper.</p>");
}

QByteArray httpResponse(const QByteArray &status, const QByteArray &contentType,
                        const QByteArray &body)
{
    QByteArray response = "HTTP/1.1 " + status + "\r\n";
    response += "Content-Type: " + contentType + "\r\n";
    response += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
    response += "Connection: close\r\n\r\n";
    response += body;
    return response;
}

} // namespace

LoopbackServer::LoopbackServer(quint16 port, QObject *parent)
    : QObject(parent)
    , port_(port)
{
}

LoopbackServer::~LoopbackServer()
{
    stop();
}

bool LoopbackServer::start()
{
    if (server_.isListening()) {
        return true;
    }
    if (!server_.listen(QHostAddress::LocalHost, port_)) {
        const bool inUse = server_.serverError() == QAbstractSocket::AddressInUseError;
        emit failed(inUse ? LoopbackFailure::PortInUse : LoopbackFailure::SocketError);
        return false;
    }
    port_ = server_.serverPort();
    connect(&server_, &QTcpServer::newConnection, this, [this] {
        while (QTcpSocket *socket = server_.nextPendingConnection()) {
            // WR-05: bound the socket's own read buffer BEFORE readyRead is
            // connected, so no single notification can hand us more than the
            // declared request allowance.
            socket->setReadBufferSize(kMaxRequestBytes);
            pending_.insert(socket, QByteArray());
            connect(socket, &QTcpSocket::readyRead, this,
                    [this, socket] { handleConnection(socket); });
            // A pending connection can already carry bytes before readyRead
            // is connected; read them now or the callback would wait forever.
            if (socket->bytesAvailable() > 0) {
                handleConnection(socket);
            }
            connect(socket, &QTcpSocket::disconnected, this, [this, socket] {
                pending_.remove(socket);
                socket->deleteLater();
            });
        }
    });
    return true;
}

void LoopbackServer::stop()
{
    server_.close();
    const QList<QTcpSocket *> sockets = pending_.keys();
    pending_.clear();
    for (QTcpSocket *socket : sockets) {
        socket->disconnect(this);
        socket->abort();
        socket->deleteLater();
    }
}

void LoopbackServer::handleConnection(QTcpSocket *socket)
{
    auto it = pending_.find(socket);
    if (it == pending_.end()) {
        return; // already answered or rejected — never reuse a closed request
    }
    QByteArray &buffer = it.value();

    // Consume only what still fits in the allowance. Bytes the peer already
    // delivered beyond it are an immediate rejection: they are never appended.
    const qint64 remaining = kMaxRequestBytes - buffer.size();
    const bool overflow = socket->bytesAvailable() > remaining;
    if (!overflow) {
        buffer.append(socket->read(remaining));
    }
    if (overflow || buffer.size() > kMaxRequestBytes) {
        // Drop the socket from tracking FIRST so further readyRead signals
        // cannot append to (or answer) this request twice.
        pending_.remove(socket);
        // Discard whatever is already buffered without retaining it: this frees
        // the bounded read buffer so the kernel keeps accepting the peer's
        // remaining bytes while the rejection is delivered. Nothing from here
        // is ever appended to a request.
        qint64 discarded = 0;
        while (discarded < kMaxDiscardBytes) {
            const QByteArray chunk = socket->read(4096);
            if (chunk.isEmpty()) {
                break;
            }
            discarded += chunk.size();
        }
        socket->write(httpResponse("413 Payload Too Large", "text/plain", "request too large"));
        socket->flush();
        // Closing while the peer is still writing makes the kernel reset the
        // connection, which discards this response. Let the event loop turn
        // once so the peer can read the rejection, then close.
        QTimer::singleShot(100, socket, [socket] { socket->disconnectFromHost(); });
        return;
    }
    if (!buffer.contains("\r\n\r\n")) {
        return; // headers not complete yet — wait for more bytes
    }
    const QByteArray request = buffer;
    pending_.remove(socket);
    processRequest(socket, request);
}

void LoopbackServer::processRequest(QTcpSocket *socket, const QByteArray &request)
{
    // Only the request line matters; a browser may follow up with favicon
    // requests that must be ignored without disturbing the wait.
    const int lineEnd = request.indexOf("\r\n");
    const QByteArray requestLine = lineEnd >= 0 ? request.left(lineEnd) : request;
    const QList<QByteArray> parts = requestLine.split(' ');
    if (parts.size() < 2 || parts.at(0) != "GET") {
        socket->write(httpResponse("400 Bad Request", "text/plain", "bad request"));
        socket->disconnectFromHost();
        return;
    }

    const QUrl target = QUrl::fromEncoded(parts.at(1));
    const QUrlQuery query(target);
    const QString code = query.queryItemValue(QStringLiteral("code"), QUrl::FullyDecoded);
    const QString state = query.queryItemValue(QStringLiteral("state"), QUrl::FullyDecoded);

    if (target.path() != QStringLiteral("/") || code.isEmpty() || state.isEmpty()) {
        // Every non-callback request is ignored: answer politely and keep
        // waiting for the real callback.
        socket->write(httpResponse("404 Not Found", "text/plain", "not found"));
        socket->disconnectFromHost();
        return;
    }

    socket->write(httpResponse("200 OK", "text/html; charset=utf-8", successPage()));
    socket->flush();
    socket->disconnectFromHost();

    // One-shot: release the port before reporting, so a retry can bind it.
    stop();
    emit callbackReceived(code, state);
}

} // namespace whisper::kick
