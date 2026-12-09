#pragma once

#include <QByteArray>
#include <QNetworkReply>

namespace whisper {

// A network reply buffers its whole body in memory before completion, so an
// unresponsive or hostile endpoint can make the client allocate without limit
// no matter how the parsed content is validated afterwards. These two helpers
// are the one policy every REST/GET consumer shares:
//
//   guardResponseSize(reply, cap)  - attaches to downloadProgress and aborts
//                                    the reply as soon as the wire claims more
//                                    than `cap` bytes;
//   readBoundedBody(reply, cap)    - the bounded read replacement for
//                                    readAll(), which refuses an already
//                                    buffered oversized body outright.
//
// The receiver of the connection is the reply itself, so the guard dies with
// the reply and needs no bookkeeping at the call site.
inline void guardResponseSize(QNetworkReply *reply, qint64 maxBytes)
{
    if (reply == nullptr || maxBytes <= 0) {
        return;
    }
    QObject::connect(reply, &QNetworkReply::downloadProgress, reply,
                     [reply, maxBytes](qint64 received, qint64 total) {
        if (received > maxBytes || total > maxBytes) {
            reply->abort();
        }
    });
}

inline QByteArray readBoundedBody(QNetworkReply *reply, qint64 maxBytes)
{
    if (reply == nullptr) {
        return {};
    }
    if (maxBytes > 0 && reply->bytesAvailable() > maxBytes) {
        return {};
    }
    return reply->readAll();
}

} // namespace whisper
