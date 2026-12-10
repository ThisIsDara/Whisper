#pragma once

// The typed vocabulary every kick/ file shares: the three-ID rule, the
// descriptor and auth result types carrying the D-09/D-11 failure vocabulary,
// the wss URL allowlist guard, and the timing constants plans 03/04 consume.
// No endpoint string lives here — KickRest.cpp is the only home of kick.com
// URLs (the standing isolation rule).

#include <QByteArray>
#include <QString>
#include <QUrl>
#include <QVector>

#include <expected>
#include <optional>

namespace whisper::kick {

// ── The three-ID rule ─────────────────────────────────────────────────────
// A Kick channel address is THREE distinct ids (user / channel / chatroom);
// the anti-pattern is one interchangeable int or string (the anti-reference:
// chatterino2's plain-QString userID). Distinct types make a slug/chatroom/
// user mixup a compile error, not a runtime bug.
struct UserId {
    qint64 value = 0;
    bool operator==(const UserId &) const = default;
};

struct ChannelId {
    qint64 value = 0;
    bool operator==(const ChannelId &) const = default;
};

struct ChatroomId {
    qint64 value = 0;
    bool operator==(const ChatroomId &) const = default;
};

// The one-shot open-time status snapshot (05-02, D5-05). The channel feed
// carries live/offline transitions and the title but no viewer count (the
// recorded corpus has zero viewer_count/is_live hits), so the count is an
// OPEN-TIME snapshot — it must never be presented as a live counter.
//
// viewerCount is -1 when unknown; viewerCountKnown keeps a real parsed 0
// distinguishable from "no count" (`viewerCount >= 0` is the render gate).
// A known-offline snapshot carries no count and no title.
struct ChannelStatus {
    bool known = false;
    bool live = false;
    qint64 viewerCount = -1;
    bool viewerCountKnown = false;
    QString streamTitle;
    bool operator==(const ChannelStatus &) const = default;
};

// 261208-sub-badges: one channel-authored subscriber badge tier. The chat
// message itself never carries this artwork — only the channel GET does
// (`subscriber_badges[]`), keyed by the subscriber's month count in the
// legacy badge. imageUrl is allowlisted to Kick's files host at parse time.
struct SubscriberBadgeTier {
    qint64 months = 0;
    QString imageUrl;
    bool operator==(const SubscriberBadgeTier &) const = default;
};

// The one validator both the channel-document parse and the id-cache read use.
// Subscriber art crosses into QML's Image.source, so it stays a well-formed
// https URL on Kick's own files host, on the subscriber-badge path, with no
// userinfo/query/fragment. Anything else is dropped (the local SVG stays).
inline QString allowedSubscriberBadgeUrl(const QString &raw)
{
    if (raw.isEmpty()) {
        return {};
    }
    const QUrl url(raw);
    if (!url.isValid() || url.scheme() != QLatin1String("https")) {
        return {};
    }
    if (url.host().compare(QLatin1String("files.kick.com"), Qt::CaseInsensitive) != 0) {
        return {};
    }
    if (!url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment()) {
        return {};
    }
    if (!url.path().startsWith(QLatin1String("/channel_subscriber_badges/"))) {
        return {};
    }
    return url.toString();
}

struct ChannelIds {
    UserId user;
    ChannelId channel;
    ChatroomId chatroom;
    // The open-time channel status snapshot riding the SAME channel GET
    // (05-02, D5-05). Deliberately optional and SEPARATE from the ids:
    // nullopt means "this body carried no parseable status" (unknown, never a
    // lookup failure), and a body with "livestream": null is still a perfectly
    // valid channel. Never fold status into the id-presence decision — an
    // offline channel would become NotFound.
    std::optional<ChannelStatus> status;
    // 261208-sub-badges: ascending by months; empty when the channel authored
    // none (the local bundled SVG then stays the badge).
    QVector<SubscriberBadgeTier> subscriberBadges;
    bool operator==(const ChannelIds &) const = default;
};

// ── Descriptor ────────────────────────────────────────────────────────────
// The realtime connection-descriptor answer. A Pusher-shaped answer
// (credentials with app_key/cluster instead of url) parses here too:
// provider "pusher" with an empty wssUrl — recorded as offered-but-
// unsupported-this-phase, never a crash (Pattern 2: declare both accepted
// providers, hardcode neither transport).
struct DescriptorInfo {
    QString provider;
    QUrl wssUrl; // UNVALIDATED here — validate at the point of use (plan 03's
                 // transport calls validateWssUrl before any socket opens)
};

// ── The failure vocabulary (D-09/D-11) ────────────────────────────────────
// notfound: 404, or a 200 whose payload lacks the id fields.
// blocked:  HTTP 403, a Cloudflare challenge body, or a TLS-handshake refusal
//           — explicitly detected so a generic error can never mask it
//           (Pitfall 2: "Kick blocked the channel lookup", never a generic
//           network error).
// connect: every other failure (timeout, DNS, 5xx, unparseable body).
enum class FailureReason {
    NotFound,
    Blocked,
    Connect,
};

// detail is a human-oriented reason string for logs/panel copy; bodyExcerpt
// is the first 200 response bytes for diagnostics (the public v2 lookup
// carries no token/cookie, and neither ever does — V3/V7).
struct LookupError {
    FailureReason reason;
    int httpStatus = 0;
    QString detail;
    QByteArray bodyExcerpt;
};
using LookupResult = std::expected<ChannelIds, LookupError>;

struct DescriptorError {
    FailureReason reason;
    int httpStatus = 0;
    QString detail;
};
using DescriptorResult = std::expected<DescriptorInfo, DescriptorError>;

// The guest JWT is an opaque QString end-to-end: never parsed, never logged,
// never stored beyond the connection object's lifetime.
struct AuthError {
    FailureReason reason;
    int httpStatus = 0;
    QString detail;
};
using AuthResult = std::expected<QString, AuthError>;

// ── The write vocabulary (04-02) ──────────────────────────────────────────
// The authenticated write surface's own failure enum, deliberately SEPARATE
// from the read-path FailureReason: a write has no "blocked/challenge" arm,
// and its 401 means "refresh once", not "the channel is gone".
//
// Unauthorized  → 401: the token is stale/absent — one refresh, one retry.
// Forbidden     → 403: the server's authoritative permission verdict.
// NotFound      → 404: the message/user/channel no longer exists.
// RateLimited   → 429: Retry-After read into retryAfterSeconds when present.
// InvalidRequest→ 400/422: the server rejected the action or target (bad body,
//                  protected user, stale target, etc.). Not proof of absence.
// Server        → 5xx: Kick-side failure, retry-shaped but not automatic.
// Network       → transport: timeout, DNS, TLS, cancellation.
//
// detail is a HUMAN-ORIENTED reason string for logs; bodyExcerpt is the first
// 200 RESPONSE bytes for diagnostics only. Neither ever carries the request's
// chat content, the bearer token, or an Authorization value (T-04-09): the
// excerpt is response-side only, and a token never appears in a response body
// (it is a request header).
enum class WriteFailure {
    Unauthorized,
    Forbidden,
    NotFound,
    RateLimited,
    InvalidRequest,
    Server,
    Network,
};

struct WriteError {
    WriteFailure reason = WriteFailure::Network;
    int httpStatus = 0;
    QString detail;
    QByteArray bodyExcerpt;
    int retryAfterSeconds = 0;
};

// The send acknowledgement: the ONLY identity a write is allowed to invent,
// and it is not invented — it is the server's returned uuid. The row itself
// appears later, when the WebSocket echo carrying this uuid arrives.
struct SendReceipt {
    QString messageId;
};

using WriteResult = std::expected<SendReceipt, WriteError>;

// A void success for the later delete/ban verbs (no receipt needed) — keeps
// one result vocabulary across every write call.
struct Unit {
};
using VoidResult = std::expected<Unit, WriteError>;

// ── The wss URL guard (RESEARCH V6 mitigation) ────────────────────────────
// The descriptor is FETCHED over HTTPS from a hardcoded host, but its ANSWER
// is untrusted input. Every wss URL the app could ever open passes this check
// before any socket opens; plan 03's transport calls it first thing in open().
inline bool validateWssUrl(const QUrl &url)
{
    if (url.scheme() != QStringLiteral("wss")) {
        return false; // http, https, ws, and empty/garbage URLs all die here
    }
    const QString host = url.host(); // QUrl normalizes hosts to lowercase
    if (host.isEmpty()) {
        return false;
    }
    return host == QStringLiteral("kick.com")
        || host == QStringLiteral("web.kick.com")
        || host == QStringLiteral("platform.kick.com")
        || host.endsWith(QStringLiteral(".platform.kick.com"));
}

// ── Timing constants (consumed by plans 03/04) ────────────────────────────
// Integer milliseconds everywhere, armed-from-reply per the CONN-02 precision
// contract: refresh arms at (connect reply ttl − margin), the watchdog at
// (reply ping interval × factor) — never at hardcoded wall-clock guesses.
inline constexpr qint64 kTokenRefreshMarginMs = 10'000;  // arm refresh at ttl − 10 s
inline constexpr double kHeartbeatWatchdogFactor = 1.5;   // silent past ping × 1.5 → reconnect
inline constexpr qint64 kSustainedOfflineMs = 5 * 60'000; // chip → Offline + sustained-loss row (D-16)

// Terminal-code wait ladder, minutes-scale (plan 04 adds jitter so
// mass-refused clients don't thunder-herd).
inline constexpr qint64 kTerminalLadderMs[4] = {
    5 * 60'000, 10 * 60'000, 20 * 60'000, 30 * 60'000,
};

// ── Lifecycle policy (plan 04) ─────────────────────────────────────────────
// The close-code bands (ARCHITECTURE.md:345): 3000-3499 / 4000-4499 → backoff
// reconnect; 3500-3999 / 4500-4999 → terminal (fresh identity + the
// minutes-scale ladder above). Every other code — 0, unset, bands Kick has
// never sent — takes the SAFE default (reconnect) AND logs the raw code
// (A5: no Kick close code has ever been observed; retry with evidence).
enum class ClosePolicy {
    Reconnect,
    Terminal,
};

inline constexpr int kBackoffJitterPercent = 20; // ±20%, drawn at the consumption site
inline constexpr int kTerminalJitterPercent = 25; // ladder waits draw [0, +25%]
inline constexpr int kWatchdogCloseCode = 3000;  // reconnect-band: the watchdog's own drop

// Bounds-check for reply-driven timers: a hostile/garbage ttl or ping can
// never wedge or flood the session — values beyond a day simply don't arm.
inline constexpr qint64 kMaxArmableTimerMs = 24LL * 60 * 60'000;

// Refresh arms at (ttl − margin) from the CONNECT REPLY's own field,
// INTEGER milliseconds — never a hardcoded wall-clock constant (CONN-02
// precision: 2700 s and 25 s are starting points the server confirms, not
// facts the app assumes). A ttl already inside the margin arms at once.
[[nodiscard]] constexpr qint64 nextRefreshDelayMs(qint64 ttlSeconds)
{
    const qint64 delay = ttlSeconds * 1000 - kTokenRefreshMarginMs;
    return delay > 0 ? delay : 0;
}

// Silence past ping × 1.5 — INTEGER arithmetic (kHeartbeatWatchdogFactor
// 1.5 as ×3/2: 25 s → 37500 ms, never a double multiply). A garbage
// interval yields 0 = "do not arm".
[[nodiscard]] constexpr qint64 watchdogTimeoutMs(qint64 pingSeconds)
{
    return pingSeconds > 0 ? pingSeconds * 1000 * 3 / 2 : 0;
}

// The close-code bands: 3000-3499 / 4000-4499 → backoff; 3500-3999 /
// 4500-4999 → terminal; anything else → the safe default (reconnect)
// with the raw code logged (A5).
[[nodiscard]] constexpr ClosePolicy classifyCloseCode(int closeCode)
{
    if ((closeCode >= 3000 && closeCode < 3500)
        || (closeCode >= 4000 && closeCode < 4500)) {
        return ClosePolicy::Reconnect;
    }
    if ((closeCode >= 3500 && closeCode < 4000)
        || (closeCode >= 4500 && closeCode < 5000)) {
        return ClosePolicy::Terminal;
    }
    return ClosePolicy::Reconnect;
}

// Jitter at the CONSUMPTION site only (ExponentialBackoff stays pure):
// percent ∈ [-100, 100] — backoff draws ±20, the ladder draws [0, +25].
// The result never drops below 1 ms.
[[nodiscard]] constexpr qint64 applyPercentJitter(qint64 baseMs, int percent)
{
    const qint64 scaled = baseMs * (100 + percent) / 100;
    return scaled > 0 ? scaled : 1;
}

// The terminal-code escalation ladder: pure delay computation plus the
// consecutive-terminal count. The source notes terminals/successes; the
// wait for rung N (0-based, clamped to [0,3]) is the rung × (1 + jitter%)
// — mass-refused clients never thunder-herd.
class TerminalLadder
{
public:
    [[nodiscard]] static constexpr qint64 delayMsFor(int rung, int jitterPercent)
    {
        const int index = rung < 0 ? 0 : (rung > 3 ? 3 : rung);
        return kTerminalLadderMs[index] * (100 + jitterPercent) / 100;
    }

    [[nodiscard]] int consecutive() const { return consecutive_; }
    void noteTerminal() { consecutive_ = consecutive_ < 1000 ? consecutive_ + 1 : consecutive_; }
    // A successful connect resets the ladder — the next terminal starts at
    // the 5-minute rung again.
    void noteSuccess() { consecutive_ = 0; }

private:
    int consecutive_ = 0;
};

} // namespace whisper::kick
