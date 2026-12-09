#pragma once

#include "kick/KickHistoryParser.h"
#include "kick/KickTypes.h"
#include "kick/ProxyProbeOutcome.h"

#include <QByteArray>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QSet>
#include <QUuid>

#include <functional>
#include <optional>

class QNetworkProxy;

namespace whisper::kick {

// The HTTP seam for the three Kick endpoints, structured like Helix's
// makeRequest (chatterino2/src/providers/twitch/api/Helix.cpp:4212): ONE
// private request builder feeding typed wrappers, each completing exactly
// once with a std::expected carrying the D-09/D-11 failure vocabulary.
// Chatterino's NetworkRequest wrapper is deliberately NOT ported — QNAM is
// called directly (locked stack, 01-PATTERNS.md:355).
//
// QNAM is async by design: no blocking waits, no nested event loops — the
// GUI thread only ever sees finished callbacks. Every request sets the
// honest User-Agent: Whisper/<version> (D-12) on every call including the
// --probe path: a block against it is recorded evidence, never a problem
// to engineer around. No Client-ID/Authorization headers — the anonymous
// read path has neither.
class KickRest : public QObject
{
    Q_OBJECT

public:
    using LookupCallback = std::function<void(LookupResult)>;
    using DescriptorCallback = std::function<void(DescriptorResult)>;
    using AuthCallback = std::function<void(AuthResult)>;
    using HistoryCallback = std::function<void(HistoryResult)>;
    using ProxyProbeCallback = std::function<void(ProxyProbeOutcome)>;

    explicit KickRest(QObject *parent = nullptr);
    ~KickRest() override;

    KickRest(const KickRest &) = delete;
    KickRest &operator=(const KickRest &) = delete;

    // GET /api/v2/channels/{slug} → ChannelIds. 404 or a 200 lacking the id
    // fields → NotFound; HTTP 403, a Cloudflare challenge body, or a TLS
    // handshake refusal → Blocked (explicit detection — a generic network
    // error must NEVER mask it, Pitfall 2); everything else → Connect.
    void resolveChannel(const QString &slug, LookupCallback done);

    // POST /api/v1/realtime/channels/{channel}/chat/connection — the body
    // declares BOTH accepted providers (pusher + centrifugo; Pattern 2: the
    // October Pusher revocation is the proof hardcoded transports die).
    // The answer's wssUrl is UNVALIDATED here — plan 03's transport calls
    // validateWssUrl at the point of use, before any socket opens.
    void requestDescriptor(ChannelId channel, const QUuid &clientUuid, DescriptorCallback done);

    // POST /api/v1/realtime/connection — the channelless variant (RESEARCH
    // connection map: it serves every chat). The manual chatroom-ID rung of
    // the D-09 ladder has no channel id to scope, so it negotiates here;
    // same body, same answer shape, same validation contract.
    void requestGeneralDescriptor(const QUuid &clientUuid, DescriptorCallback done);

    // POST /api/v1/realtime/auth/connection → the opaque guest JWT string.
    // The token is never parsed, never logged, never stored beyond the
    // connection object's lifetime (V3/V7).
    void requestGuestJwt(const QUuid &clientUuid, AuthCallback done);

    // GET /api/v2/channels/{channel_id}/messages (02-03) — ONE page,
    // newest-first on the wire, parsed to ascending rows plus the optional
    // pin. The NUMERIC channel id is required (the slug form of this path
    // returns the HTML SPA page, never JSON — RESEARCH §5): a non-positive
    // id answers once, synchronously, NotFound-shaped — no network call.
    // Its own short transfer timeout (a slow page must lose to the
    // live-only degradation, never gate the open — T-02-13); honest UA on
    // every call; exactly-once completion on every path that is not
    // close()-aborted.
    void fetchHistory(ChannelId channel, HistoryCallback done);

    // 05-10 (POLH-02 / D5-26): ONE isolated HTTPS probe through a CANDIDATE
    // SOCKS5 proxy. A dedicated QNetworkAccessManager per invocation carries
    // the candidate route, so the probe can neither inherit the live route nor
    // alter the application-wide proxy — nothing here touches
    // global application-proxy setter or persisted settings.
    //
    // The request is a plain GET of the existing channel endpoint with a
    // bounded 10 s transfer timeout. Completion fires EXACTLY ONCE, with the
    // neutral outcome from classifyProxyReply; close() aborts an in-flight
    // probe without firing its completion. The outcome carries no credential
    // and no response byte: proxy user/password never enter the URL and are
    // never echoed.
    void probeProxy(const QNetworkProxy &candidate, ProxyProbeCallback done);

    // The production classifier, shared with the probe completion and the
    // tests. A POSITIVE received HTTP status is Reachable with that status
    // BEFORE Qt's error enum is inspected — 403 (ContentAccessDenied) and 500
    // (InternalServerError) still mean the tunnel carried a response. Only a
    // non-positive status (no HTTP response at all) enters the fixed failure
    // mapping.
    [[nodiscard]] static ProxyProbeOutcome classifyProxyReply(const QNetworkReply &reply);

    // Idempotent teardown: aborts every in-flight reply without firing its
    // completion (plan 03's supersede/teardown path). GUI-thread-asserted.
    void close();

    // 05-16 (POLH-02): drop every pooled keep-alive socket so the next
    // request follows the currently applied application proxy. Null-safe
    // before the first request and after close(), idempotent, and clears
    // ONLY the transport connection pool — no cookies, no cache contents.
    // This is a lifecycle hook: no proxy policy lives here.
    void clearConnectionCache()
    {
        if (network_ != nullptr) {
            network_->clearConnectionCache();
        }
    }

    // ── Pure parse helpers — the ONLY surface the fixture tests exercise ──
    // Bytes in, typed results out; no I/O, no state.

    // 200 body → ChannelIds. Both documented id spellings accepted leniently
    // (flat user_id/channel_id/chatroom_id; nested user.id/id/chatroom.id),
    // and ids may arrive as numbers or strings — never trust field types.
    // Absent ids → nullopt; the caller maps that to NotFound.
    [[nodiscard]] static std::optional<ChannelIds> parseChannelBody(const QByteArray &body);

    // 200 body → the open-time status snapshot (05-02, D5-05). SEPARATE from
    // parseChannelBody by contract: "livestream": null is KNOWN-OFFLINE
    // status, not a malformed body, and must never invalidate the ids above.
    // Returns nullopt only when the body is not a JSON object, the livestream
    // field is absent, or it is present but unusable — the caller then has no
    // status (unknown), never NotFound. No second request: this parses the
    // SAME response the id lookup already fetched.
    [[nodiscard]] static std::optional<ChannelStatus> parseStatusBody(const QByteArray &body);

    // Descriptor answer → DescriptorInfo. A centrifugo answer carries the
    // credentials.url; a Pusher answer (app_key/cluster) parses to provider
    // "pusher" with an EMPTY wssUrl — offered-but-unsupported this phase,
    // recorded, never a crash. Unusable answers → nullopt.
    [[nodiscard]] static std::optional<DescriptorInfo> parseDescriptorBody(const QByteArray &body);

    // {"data":{"token":"…"}} → the opaque token string, byte-identical.
    [[nodiscard]] static std::optional<QString> parseAuthBody(const QByteArray &body);

    // (status, body, networkError) → the vocabulary. Explicit 403 /
    // Cloudflare-challenge-body / TLS-handshake-refusal detection, checked in
    // that order, so no generic path can mask a block (Pitfall 2).
    [[nodiscard]] static LookupError classifyLookupFailure(
        int httpStatus, const QByteArray &body,
        QNetworkReply::NetworkError networkError = QNetworkReply::NoError);

private:
    // THE single request seam (Helix's shape): honest UA on every call,
    // explicit per-request transfer timeout (10 s for the interactive
    // ladder, the history page's own short bound), reply tracked in
    // activeReplies_ so close() can abort in-flight work.
    QNetworkReply *makeRequest(const QUrl &url, const QByteArray &verb,
                               const QByteArray &contentType,
                               const QByteArray &body, qint64 timeoutMs);

    // Both descriptor endpoints share one implementation — the body, the
    // provider-declaring capabilities, and the answer policy are identical;
    // only the URL differs (channel-scoped vs channelless).
    void sendDescriptorRequest(const QUrl &url, const QUuid &clientUuid,
                               DescriptorCallback done);

    void retireReply(QNetworkReply *reply);

    QNetworkAccessManager *network_ = nullptr;
    QSet<QNetworkReply *> activeReplies_;
    // In-flight isolated probes, tracked ONLY so close() can abort them. Each
    // probe's own manager is its QObject parent; deleting the manager in
    // close() destroys the reply with its completion still disconnected.
    QSet<QNetworkReply *> probeReplies_;
};

} // namespace whisper::kick
