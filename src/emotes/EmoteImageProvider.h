#pragma once

#include <QByteArray>
#include <QHash>
#include <QImage>
#include <QNetworkAccessManager>
#include <QPointer>
#include <QSet>
#include <QSize>
#include <QString>
#include <QVector>

#include <QQuickAsyncImageProvider>

#include <cstddef>

class QNetworkDiskCache;
class QNetworkReply;
class QQuickImageResponse;

namespace whisper {

class EmoteRepository;

// Bounds for hostile CDN bytes (T-3-02). QImageReader's allocation limit is
// per image in MiB; the LRU budget below bounds the aggregate decoded RGBA.
inline constexpr int kEmoteAllocationLimitMb = 64;
inline constexpr int kMaxAnimationFrames = 240;
// The compressed file itself: an animated WebP at 4x is well under this, so a
// much larger body is a hostile/broken response and is never decoded.
inline constexpr qsizetype kMaxEmoteFileBytes = 16 * 1024 * 1024;
inline constexpr qsizetype kFrameCacheByteBudget = 64 * 1024 * 1024;

// One decoded frame and its reported delay (ms). Format-agnostic: WebP, GIF
// and PNG all land in this same vector through QImageReader.
struct EmoteFrame {
    QImage image;
    int delayMs = 0;
};

// LRU of decoded frame vectors, bounded by an RGBA byte budget. Every access
// touches the entry; insert() evicts least-recently-used entries until the
// aggregate fits. Declared beside the provider so tests drive it directly.
class FrameCache
{
public:
    explicit FrameCache(qsizetype byteBudget = kFrameCacheByteBudget);

    const QVector<EmoteFrame> *frames(const QString &key);
    void insert(const QString &key, QVector<EmoteFrame> frames);
    void clear();

    // Deterministic clip position for the one shared tick: cumulative
    // delays, wrapping modulo total duration. Static clips return frame 0.
    // Inline so a render item can pick a frame without linking the provider.
    static int frameAt(const QVector<EmoteFrame> &frames, int tick)
    {
        if (frames.isEmpty()) {
            return 0;
        }

        int total = 0;
        for (const EmoteFrame &frame : frames) {
            total += qMax(0, frame.delayMs);
        }
        if (total <= 0) {
            // A static clip (or a GIF with no reported delays) holds frame 0.
            return 0;
        }

        // Wrap the shared monotonic tick by the clip's total duration.
        int t = tick % total;
        if (t < 0) {
            t += total;
        }

        int accumulated = 0;
        for (int i = 0; i < frames.size(); ++i) {
            accumulated += qMax(0, frames[i].delayMs);
            if (t < accumulated) {
                return i;
            }
        }
        return frames.size() - 1;
    }

    qsizetype byteCount() const { return byteCount_; }
    qsizetype entryCount() const { return entries_.size(); }

private:
    struct Entry {
        QVector<EmoteFrame> frames;
        qsizetype bytes = 0;
        quint64 lastUse = 0;
    };

    static qsizetype bytesOf(const QVector<EmoteFrame> &frames);
    void evictToBudget();

    QHash<QString, Entry> entries_;
    qsizetype byteBudget_;
    qsizetype byteCount_ = 0;
    quint64 useClock_ = 0;
};

// Parsed `image://emote/<source>-<id>[/<frame>]` id. valid is false unless the
// source is `kick` with a ^\d+$ native id or `7tv` with a 26-char Crockford
// ULID — the QML string is never interpreted as a URL or a path (T-3-01).
struct ParsedEmoteKey {
    QString source;
    QString id;
    int frame = 0;
    bool valid = false;
};

ParsedEmoteKey parseEmoteKey(const QString &id);
bool isValidNativeId(const QString &id);

// One caller waiting on an in-flight CDN GET. The frame and requested size
// travel with the waiter because the 20 ms clock can change the URL (and thus
// the caller) before the GET completes. A QPointer lets us drop waiters whose
// QML delegate was torn down mid-flight without dropping their decoded frames.
struct PendingWaiter {
    QPointer<QQuickImageResponse> response;
    int frame = 0;
    QSize requestedSize;
};

// Format-agnostic offline decode seam. No network, no provider state, no
// GUI-thread affinity — both requestImageResponse and the fixtures call it.
QVector<EmoteFrame> decodeFrames(const QByteArray &bytes);

// The read/load seam a render item needs to paint a clip. The image provider is
// the production implementation; the offline QML suite substitutes a preloaded
// fake. Deliberately NOT a QObject: the provider already is one, and a second
// QObject base would make the inheritance ambiguous. Items pick up a finished
// decode by polling clip() on the shared animation tick (a hash lookup, and
// only while the clip is still missing).
class EmoteFrameStore
{
public:
    virtual ~EmoteFrameStore() = default;

    // The decoded clip for `emoteKey` ("kick-<digits>" / "7tv-<ULID>"), or
    // nullptr. The vector is owned by the store; the caller copies it (QImage
    // is implicitly shared, so the copy is cheap) and must not retain the
    // pointer across calls.
    virtual const QVector<EmoteFrame> *clip(const QString &emoteKey) = 0;

    // Ask the store to decode `emoteKey` if it is not already in hand. Safe to
    // call repeatedly; at most one network GET per key is ever in flight.
    virtual void requestClip(const QString &emoteKey) = 0;
};

// The one `image://emote` provider, and the frame store behind the QML render
// item. requestImageResponse is reentrant: the response is created immediately,
// and every cache/catalog/network touch is marshalled to the GUI thread with a
// queued call (T-3-04). clip()/requestClip() are GUI-thread only (the cache and
// QNAM live there), which is where every QQuickItem also runs.
class EmoteImageProvider : public QQuickAsyncImageProvider, public EmoteFrameStore
{
public:
    EmoteImageProvider();
    ~EmoteImageProvider() override;

    QQuickImageResponse *requestImageResponse(const QString &id,
                                              const QSize &requestedSize) override;

    // EmoteFrameStore: what the QML render item paints from.
    const QVector<EmoteFrame> *clip(const QString &emoteKey) override;
    void requestClip(const QString &emoteKey) override;

    FrameCache &cache() { return cache_; }

    // Non-owning: Application owns the repository and outlives the engine
    // (and therefore this provider). A 7tv key is only ever resolved against
    // an indexed catalog emote — no QML string becomes a URL directly.
    void setRepository(EmoteRepository *repository) { repository_ = repository; }

    // 05-16 (POLH-02): drop every pooled keep-alive socket so the next CDN
    // GET follows the currently applied application proxy. Null-safe before
    // the first request and after teardown, idempotent, and clears ONLY the
    // transport connection pool — the decoded frame cache, the disk cache,
    // in-flight replies and every waiter are untouched. Lifecycle hook only:
    // no proxy policy lives here.
    void clearConnectionCache()
    {
        if (network_ != nullptr) {
            network_->clearConnectionCache();
        }
    }

private:
    void startRequest(QQuickImageResponse *response, const ParsedEmoteKey &key,
                      const QSize &requestedSize);
    // One GET per cacheKey. `id` and `isSevenTv` are carried explicitly so the
    // finished lambda can build the 7TV static fallback without re-parsing a
    // QML string. `waiters` are served with their own frame/size on completion.
    void fetch(const QString &cacheKey, const QString &id, bool isSevenTv,
               const QUrl &url, bool animated, const QSize &requestedSize);
    void finishWaiters(const QVector<PendingWaiter> &waiters,
                       const QVector<EmoteFrame> &frames);
    void abortAll();

    QNetworkAccessManager *network_ = nullptr;
    QNetworkDiskCache *diskCache_ = nullptr;
    EmoteRepository *repository_ = nullptr;
    FrameCache cache_;
    QSet<QNetworkReply *> activeReplies_;
    // Keyed by the same cacheKey used for FrameCache: at most one GET per emote
    // is ever in flight, however fast the shared animation clock churns URLs.
    QHash<QString, QVector<PendingWaiter>> pending_;
};

} // namespace whisper
