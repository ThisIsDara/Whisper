#include "emotes/EmoteImageProvider.h"

#include "emotes/EmoteCatalog.h"
#include "emotes/EmoteRepository.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QImageReader>
#include <QMetaObject>
#include <QNetworkAccessManager>
#include <QNetworkDiskCache>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QQuickImageResponse>
#include <QQuickTextureFactory>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QThread>
#include <QUrl>

#include <algorithm>
#include <utility>

namespace whisper {

namespace {

// One bounded request seam for every native emote GET.
constexpr int kRequestTimeoutMs = 15000;

class EmoteImageResponse : public QQuickImageResponse
{
    Q_OBJECT

public:
    QQuickTextureFactory *textureFactory() const override
    {
        return QQuickTextureFactory::textureFactoryForImage(image_);
    }

    void setImage(QImage image) { image_ = std::move(image); }

    // finish() must be the response's final action — the engine deletes it
    // on finished(), so nothing may touch it afterwards.
    void finish() { emit finished(); }

    void cancel() override { canceled_ = true; }
    bool canceled() const { return canceled_; }

private:
    QImage image_;
    bool canceled_ = false;
};

QUrl nativeEmoteUrl(const QString &id)
{
    // The ONLY verified Kick native path (03-RESEARCH §"Kick native emotes").
    // The id has already passed ^\d+$; it is never fed a QML-supplied URL.
    return QUrl(QStringLiteral("https://files.kick.com/emotes/") + id
                + QStringLiteral("/fullsize"));
}

// QML supplies sourceSize (28x28 in MessageDelegate) but the CDN serves much
// larger originals (e.g. Kick's 70x70). The caller scales only the ONE frame a
// waiter draws, smoothly, at serve time — never the whole clip: rescaling every
// frame for every waiter did N×frames smooth transforms on the GUI thread when
// a popular emote appeared in N rows.
QImage scaledFrame(const QImage &source, const QSize &requestedSize)
{
    if (requestedSize.isEmpty() || source.isNull()) {
        return source;
    }
    const QSize target = source.size().scaled(requestedSize, Qt::KeepAspectRatio);
    if (target.isValid() && target != source.size()) {
        return source.scaled(target, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    return source;
}

} // namespace

bool isValidNativeId(const QString &id)
{
    static const QRegularExpression digits(QStringLiteral("^\\d+$"));
    return !id.isEmpty() && digits.match(id).hasMatch();
}

ParsedEmoteKey parseEmoteKey(const QString &raw)
{
    ParsedEmoteKey result;
    const QString idPart = raw.section(QLatin1Char('/'), 0, 0);
    const int dash = idPart.indexOf(QLatin1Char('-'));
    if (dash <= 0) {
        return result;
    }

    const QString source = idPart.left(dash);
    const QString nativeId = idPart.mid(dash + 1);
    const bool isKick = source == QStringLiteral("kick");
    const bool isSevenTv = source == QStringLiteral("7tv");
    if (!isKick && !isSevenTv) {
        return result;
    }
    // A 7tv key must be a 26-char Crockford ULID before it can name a URL.
    if (isKick ? !isValidNativeId(nativeId)
               : !EmoteRepository::isValidSevenTvId(nativeId)) {
        return result;
    }

    if (raw.contains(QLatin1Char('/'))) {
        bool ok = false;
        const int frame = raw.section(QLatin1Char('/'), 1, 1).toInt(&ok);
        if (!ok || frame < 0) {
            return result;
        }
        result.frame = frame;
    }

    result.source = source;
    result.id = nativeId;
    result.valid = true;
    return result;
}

QVector<EmoteFrame> decodeFrames(const QByteArray &bytes)
{
    QVector<EmoteFrame> frames;
    if (bytes.isEmpty() || bytes.size() > kMaxEmoteFileBytes) {
        return frames; // nothing to decode, or a body too large to be real
    }

    QBuffer buffer;
    buffer.setData(bytes);
    if (!buffer.open(QIODevice::ReadOnly)) {
        return frames;
    }

    QImageReader reader(&buffer);
    reader.setAllocationLimit(kEmoteAllocationLimitMb);

    if (reader.supportsAnimation()) {
        const int bounded = std::min(reader.imageCount(), kMaxAnimationFrames);
        if (bounded <= 0) {
            // An animation-format reader that reports no frames still gets
            // one honest read — some handlers leave imageCount() at -1.
            const QImage image = reader.read();
            if (!image.isNull()) {
                frames.append(EmoteFrame{image, 0});
            }
            return frames;
        }

        frames.reserve(bounded);
        // Track the aggregate decoded RGBA while reading. QImageReader's
        // allocation limit is PER image, so a hostile 16 MiB animated file
        // could otherwise decode up to kMaxAnimationFrames frames of tens of
        // MiB each (gigabytes) before the LRU budget is ever consulted. Stop
        // once the clip busts the same byte budget the cache enforces — the
        // emote still renders, just as a truncated animation.
        qsizetype decodedBytes = 0;
        for (int i = 0; i < bounded; ++i) {
            const QImage image = reader.read();
            if (image.isNull()) {
                break;
            }
            decodedBytes += static_cast<qsizetype>(image.sizeInBytes());
            if (decodedBytes > kFrameCacheByteBudget && !frames.isEmpty()) {
                break;
            }
            frames.append(EmoteFrame{image, reader.nextImageDelay()});
        }
        return frames;
    }

    // A static PNG/WebP — one frame with no delay.
    const QImage image = reader.read();
    if (!image.isNull()) {
        frames.append(EmoteFrame{image, 0});
    }
    return frames;
}

FrameCache::FrameCache(qsizetype byteBudget)
    : byteBudget_(byteBudget)
{
}

qsizetype FrameCache::bytesOf(const QVector<EmoteFrame> &frames)
{
    qsizetype total = 0;
    for (const EmoteFrame &frame : frames) {
        total += static_cast<qsizetype>(frame.image.sizeInBytes());
    }
    return total;
}

const QVector<EmoteFrame> *FrameCache::frames(const QString &key)
{
    auto it = entries_.find(key);
    if (it == entries_.end()) {
        return nullptr;
    }
    it->lastUse = ++useClock_;
    return &it->frames;
}

void FrameCache::insert(const QString &key, QVector<EmoteFrame> frames)
{
    const qsizetype bytes = bytesOf(frames);
    auto it = entries_.find(key);
    if (it != entries_.end()) {
        byteCount_ -= it->bytes;
        it->frames = std::move(frames);
        it->bytes = bytes;
        it->lastUse = ++useClock_;
    } else {
        Entry entry;
        entry.frames = std::move(frames);
        entry.bytes = bytes;
        entry.lastUse = ++useClock_;
        entries_.insert(key, std::move(entry));
    }
    byteCount_ += bytes;
    evictToBudget();
}

void FrameCache::evictToBudget()
{
    while (byteCount_ > byteBudget_ && !entries_.isEmpty()) {
        auto lru = entries_.begin();
        for (auto it = entries_.begin(); it != entries_.end(); ++it) {
            if (it->lastUse < lru->lastUse) {
                lru = it;
            }
        }
        byteCount_ -= lru->bytes;
        entries_.erase(lru);
    }
}

void FrameCache::clear()
{
    entries_.clear();
    byteCount_ = 0;
}

EmoteImageProvider::EmoteImageProvider()
{
    network_ = new QNetworkAccessManager(this);
    // Deliberately NO cookie jar and NO auth header: image bytes come from a
    // public CDN, and Kick credentials must never leave the protocol layer
    // (T-3-03). QNetworkAccessManager installs no cookie jar by default.

    diskCache_ = new QNetworkDiskCache(this);
    const QString cacheDir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation)
                           + QStringLiteral("/emote-images");
    diskCache_->setCacheDirectory(cacheDir);
    diskCache_->setMaximumCacheSize(static_cast<qint64>(kFrameCacheByteBudget));
    network_->setCache(diskCache_);
}

EmoteImageProvider::~EmoteImageProvider()
{
    abortAll();
}

void EmoteImageProvider::abortAll()
{
    const QSet<QNetworkReply *> replies = activeReplies_;
    for (QNetworkReply *reply : replies) {
        if (reply) {
            // abort() can emit finished() synchronously. Detach first so the
            // finished lambda (which reads/decodes and finishes responses)
            // cannot run during our own destruction — the discipline every
            // other reply owner here already follows (KickRest/KickWrite/
            // EmoteCatalog).
            reply->disconnect(this);
            reply->abort();
        }
    }
}

QQuickImageResponse *EmoteImageProvider::requestImageResponse(const QString &id,
                                                              const QSize &requestedSize)
{
    // No parent: the engine owns the response once this method returns. If
    // the caller is the render thread, move the response to the GUI thread
    // so finished()/textureFactory() and all our state access live there.
    auto *response = new EmoteImageResponse();
    QThread *guiThread = QCoreApplication::instance() ? QCoreApplication::instance()->thread()
                                                      : nullptr;
    if (guiThread && QThread::currentThread() != guiThread) {
        response->moveToThread(guiThread);
    }

    const ParsedEmoteKey key = parseEmoteKey(id);
    if (!key.valid) {
        // A null image response: no URL and no cache key were built at all.
        QMetaObject::invokeMethod(response, [response] {
            response->setImage(QImage());
            response->finish();
        }, Qt::QueuedConnection);
        return response;
    }

    // Everything below touches QNAM / FrameCache, which are GUI-thread only.
    // requestedSize travels with the caller so a GET that lands after the
    // animation clock has moved on still serves the right frame and size.
    QMetaObject::invokeMethod(response, [this, response, key, requestedSize] {
        startRequest(response, key, requestedSize);
    }, Qt::QueuedConnection);
    return response;
}

const QVector<EmoteFrame> *EmoteImageProvider::clip(const QString &emoteKey)
{
    if (const QVector<EmoteFrame> *cached = cache_.frames(emoteKey)) {
        return cached;
    }
    // A 7TV emote whose animated file is absent or undecodable ages a single
    // still under "<key>-static". The render item asks for the plain key, so
    // alias it here — otherwise the item would poll forever for a clip the
    // provider did decode.
    return cache_.frames(emoteKey + QStringLiteral("-static"));
}

void EmoteImageProvider::requestClip(const QString &emoteKey)
{
    if (clip(emoteKey)) {
        return;
    }
    const ParsedEmoteKey key = parseEmoteKey(emoteKey);
    if (!key.valid || key.frame != 0) {
        return; // the key can never name a decodable clip
    }
    // A null response: there is no image:// QML request behind this one, the
    // render item just wants the frames cached. pending_ still enforces one
    // GET per key, and finishWaiters() skips the null waiter harmlessly.
    startRequest(nullptr, key, QSize());
}

void EmoteImageProvider::startRequest(QQuickImageResponse *generic, const ParsedEmoteKey &key,
                                      const QSize &requestedSize)
{
    // `generic` is null for the frame-store path (EmoteItem). A non-null value
    // must be one of our own responses.
    auto *response = generic ? qobject_cast<EmoteImageResponse *>(generic) : nullptr;
    if (generic && !response) {
        return;
    }
    Q_ASSERT(!QCoreApplication::instance()
             || QThread::currentThread() == QCoreApplication::instance()->thread());

    const QString cacheKey = key.source + QStringLiteral("-") + key.id;
    if (const QVector<EmoteFrame> *cached = cache_.frames(cacheKey)) {
        if (response) {
            finishWaiters(QVector<PendingWaiter>{PendingWaiter{response, key.frame, requestedSize}},
                          *cached);
        }
        return;
    }

    // Presence in pending_ means a GET is already in flight for this key.
    // Every later caller — an image:// waiter or a frame-store poll — just
    // joins that GET instead of starting a second one.
    if (auto inFlight = pending_.find(cacheKey); inFlight != pending_.end()) {
        if (response) {
            inFlight->append(PendingWaiter{response, key.frame, requestedSize});
        }
        return;
    }

    QVector<PendingWaiter> waiters;
    if (response) {
        waiters.append(PendingWaiter{response, key.frame, requestedSize});
    }

    const bool isSevenTv = key.source == QStringLiteral("7tv");
    QUrl url;
    if (isSevenTv) {
        // T-3-08: the id is already a validated ULID; the repository check
        // rejects anything not indexed, and imageUrlFor builds ONLY https URLs
        // from the allowlisted host + the catalog's stored file name.
        const CatalogEmote *emote = repository_ ? repository_->findById(key.id) : nullptr;
        if (!emote) {
            finishWaiters(waiters, {});
            return;
        }
        const auto built = EmoteCatalog::imageUrlFor(*emote, true);
        if (!built.has_value()) {
            finishWaiters(waiters, {});
            return;
        }
        url = QUrl(*built);
    } else {
        url = nativeEmoteUrl(key.id);
    }
    if (!url.isValid() || url.scheme() != QStringLiteral("https")) {
        finishWaiters(waiters, {});
        return;
    }

    pending_.insert(cacheKey, waiters);
    fetch(cacheKey, key.id, isSevenTv, url, true, requestedSize);
}

void EmoteImageProvider::finishWaiters(const QVector<PendingWaiter> &waiters,
                                       const QVector<EmoteFrame> &frames)
{
    for (const PendingWaiter &waiter : waiters) {
        auto *response = qobject_cast<EmoteImageResponse *>(waiter.response.data());
        if (!response) {
            continue; // delegate was torn down while its GET was in flight
        }
        if (!frames.isEmpty()) {
            const QImage &chosen =
                frames.at(FrameCache::frameAt(frames, waiter.frame)).image;
            response->setImage(scaledFrame(chosen, waiter.requestedSize));
        }
        response->finish(); // null image → PlainText alt text in QML
    }
}

void EmoteImageProvider::fetch(const QString &cacheKey, const QString &id, bool isSevenTv,
                               const QUrl &url, bool animated, const QSize &requestedSize)
{
    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setTransferTimeout(kRequestTimeoutMs);

    QNetworkReply *reply = network_->get(request);
    activeReplies_.insert(reply);
    // A CDN emote is a few KB to a few hundred KB. Abort as soon as the wire
    // claims more than the decode cap, so a hostile body is never buffered.
    QObject::connect(reply, &QNetworkReply::downloadProgress, reply,
                     [reply](qint64 received, qint64 total) {
        if (received > kMaxEmoteFileBytes || total > kMaxEmoteFileBytes) {
            reply->abort();
        }
    });
    QObject::connect(reply, &QNetworkReply::finished, this,
                     [this, reply, cacheKey, id, isSevenTv, animated, requestedSize]() {
        if (!activeReplies_.remove(reply)) {
            reply->deleteLater();
            return;
        }
        const QByteArray bytes = reply->error() == QNetworkReply::NoError
                               ? reply->readAll() : QByteArray();
        reply->deleteLater();

        const QVector<PendingWaiter> waiters = pending_.take(cacheKey);
        const QVector<EmoteFrame> frames = decodeFrames(bytes);
        if (!frames.isEmpty()) {
            // Cache BEFORE serving. A caller cancelled by the 20 ms URL churn
            // must not throw away the decoded frames — that was why larger
            // 7TV animated GETs never stuck and the emote never loaded.
            cache_.insert(cacheKey, frames);
            finishWaiters(waiters, frames);
            return;
        }

        // 7TV static fallback: the animated file may be absent or undecodable.
        // Try the catalog's static_name under a SEPARATE cache key, reusing the
        // same bounded FrameCache and QNAM — no second cache or timer.
        if (animated && isSevenTv && repository_) {
            const CatalogEmote *emote = repository_->findById(id);
            if (emote) {
                const auto still = EmoteCatalog::imageUrlFor(*emote, false);
                if (still.has_value()) {
                    const QString staticKey = cacheKey + QStringLiteral("-static");
                    if (const QVector<EmoteFrame> *cached = cache_.frames(staticKey)) {
                        finishWaiters(waiters, *cached);
                        return;
                    }
                    QUrl staticUrl(*still);
                    if (staticUrl.isValid()
                        && staticUrl.scheme() == QStringLiteral("https")) {
                        auto it = pending_.find(staticKey);
                        const bool inFlight = it != pending_.end();
                        if (inFlight) {
                            for (const PendingWaiter &waiter : waiters) {
                                it.value().append(waiter);
                            }
                        } else {
                            pending_.insert(staticKey, waiters);
                            fetch(staticKey, id, isSevenTv, staticUrl, false, requestedSize);
                        }
                        return;
                    }
                }
            }
        }
        // No decodable frames at all yields a null image: the QML delegate
        // then shows the segment's emote name as alt text.
        finishWaiters(waiters, {});
    });
}

} // namespace whisper

#include "EmoteImageProvider.moc"
