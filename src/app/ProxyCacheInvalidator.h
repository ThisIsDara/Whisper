#pragma once

// 05-22 (POLH-02 / D5-25): the ONE app-tier cache flush that must run before a
// changed proxy reconnects any tab.
//
// Qt resolves a socket's proxy when the connection is created, so every pooled
// keep-alive connection and every live websocket created on the old route must
// be dropped before a tab reopens. The five base HTTP owners are flushed
// directly (the emote catalog, the emote image provider, the identity client,
// and each tab's REST + write pools); a source that is not a KickChatSource —
// a mock, or any future non-Kick transport — is safely skipped, because it
// holds no proxy-routed pool of its own.
//
// The owner list is returned as non-secret labels so the composition root can
// print one evidence line per flush and the runtime receipt can prove which
// pools were cleared. No credential, host, port or user name is ever included.

#include <QStringList>

#include <functional>

namespace whisper {

class ChatSource;

namespace auth {
class AuthController;
}

class EmoteCatalog;
class EmoteImageProvider;

class ProxyCacheInvalidator
{
public:
    // The registry hands its own traversal to this class rather than exposing
    // its row storage: `visit` is called once with a callable that is invoked
    // with each source pointer. TabListModel::forEachSource is the production
    // implementation supplied by Application.
    using SourceVisitor =
        std::function<void(const std::function<void(ChatSource *)> &)>;

    // Flushes every reachable owner and returns one label per flush, in the
    // fixed order: emoteCatalog, emoteImageProvider, auth, then kick:<n> for
    // each KickChatSource (n counts the cleared sources in traversal order).
    // Null owners are skipped without a label. Never throws, never blocks.
    static QStringList clear(EmoteCatalog *catalog, EmoteImageProvider *provider,
                             auth::AuthController *auth,
                             const SourceVisitor &visit);
};

} // namespace whisper
