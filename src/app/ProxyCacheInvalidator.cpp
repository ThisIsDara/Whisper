#include "app/ProxyCacheInvalidator.h"

#include "auth/AuthController.h"
#include "chat/ChatSource.h"
#include "emotes/EmoteCatalog.h"
#include "emotes/EmoteImageProvider.h"
#include "kick/KickChatSource.h"

namespace whisper {

QStringList ProxyCacheInvalidator::clear(EmoteCatalog *catalog,
                                         EmoteImageProvider *provider,
                                         auth::AuthController *auth,
                                         const SourceVisitor &visit)
{
    QStringList owners;

    // The three direct hooks. Each is null-safe by its own contract, but a
    // missing owner (a headless composition, an early teardown) simply yields
    // no label rather than a fabricated flush.
    if (catalog != nullptr) {
        catalog->clearConnectionCache();
        owners.append(QStringLiteral("emoteCatalog"));
    }
    if (provider != nullptr) {
        provider->clearConnectionCache();
        owners.append(QStringLiteral("emoteImageProvider"));
    }
    if (auth != nullptr) {
        auth->clearConnectionCache();
        owners.append(QStringLiteral("auth"));
    }

    // Per-tab pools. The concrete cast lives HERE, in the app tier: the chat
    // seam stays transport-agnostic, and a mock or future non-Kick source has
    // no pooled route to clear, so it contributes no label.
    if (visit) {
        int kickIndex = 0;
        visit([&owners, &kickIndex](ChatSource *source) {
            auto *kick = qobject_cast<kick::KickChatSource *>(source);
            if (kick == nullptr) {
                return;
            }
            // REST and write each own a QNAM pool; the source forwards to both.
            kick->clearConnectionCache();
            owners.append(QStringLiteral("kick:%1").arg(kickIndex));
            ++kickIndex;
        });
    }

    return owners;
}

} // namespace whisper
