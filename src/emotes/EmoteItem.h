#pragma once

#include "emotes/EmoteImageProvider.h"

#include <QQuickItem>
#include <QString>
#include <QVector>
#include <QtQml/qqmlregistration.h>

class QSGTexture;

namespace whisper {

// One inline emote, painted from the decoded clip.
//
// Why not Image + a frame-suffixed image:// URL: every distinct image:// URL
// becomes a fresh QQuickPixmap job on the QML image-provider reader thread, and
// the reply comes back through the event loop (reader thread -> GUI thread ->
// reader thread -> GUI thread). While that is in flight the Image has no
// texture, so under load the emote visibly disappears — with a URL per 20 ms
// tick that is a permanent flicker. The shared QQuickPixmapCache is also only
// 2 MB, so a 30-120 frame clip thrashes it and keeps re-decoding.
//
// This item instead holds the decoded QImages (implicitly shared, so the copy
// is cheap) and advances an index on the shared AnimationClock. Painting is one
// QSGSimpleTextureNode; each frame's texture is uploaded once and reused, and
// there is never a state in which the node has no texture, so an emote that
// has decoded cannot blink. QML only has to say which key this is.
class EmoteItem : public QQuickItem
{
    Q_OBJECT
    QML_ELEMENT

    // "kick-<digits>" or "7tv-<ULID>". Empty means "not an emote".
    Q_PROPERTY(QString emoteKey READ emoteKey WRITE setEmoteKey NOTIFY emoteKeyChanged)
    // False until the clip is decoded. QML shows the emote name meanwhile, so
    // a missing or failed decode degrades to readable text, never a blank hole.
    Q_PROPERTY(bool hasFrame READ hasFrame NOTIFY hasFrameChanged)
    // The frame currently painted. Exposed for the offline suite; it is also
    // the cheapest way to prove the shared clock actually advances a clip.
    Q_PROPERTY(int frameIndex READ frameIndex NOTIFY frameIndexChanged)

public:
    explicit EmoteItem(QQuickItem *parent = nullptr);
    ~EmoteItem() override;

    // The one engine-owned frame source (the image provider). Set once by the
    // app/harness before any QML loads; items never own it.
    static void setSharedStore(EmoteFrameStore *store);

    QString emoteKey() const { return emoteKey_; }
    void setEmoteKey(const QString &key);

    bool hasFrame() const { return !frames_.isEmpty(); }
    int frameIndex() const { return frameIndex_; }

signals:
    void emoteKeyChanged();
    void hasFrameChanged();
    void frameIndexChanged();

protected:
    QSGNode *updatePaintNode(QSGNode *oldNode, UpdatePaintNodeData *) override;
    void componentComplete() override;

private slots:
    // The shared 20 ms tick: advances an adopted clip, and picks up a decode
    // that completed since the last tick (a hash lookup, only while missing).
    void onTick();

private:
    void attachStore();
    void reloadClip();
    void adoptClip(const QVector<EmoteFrame> &clip);
    // 03.4: an emote is sized by HEIGHT, not boxed into a square. A 96x21
    // "om" must be 28 tall and ~128 wide, not squeezed to 28x6.
    void updateImplicitWidth();

    QString emoteKey_;
    EmoteFrameStore *store_ = nullptr;
    bool storeAttached_ = false;
    QVector<EmoteFrame> frames_;
    // Bumped whenever `frames_` is replaced, so the paint node knows its cached
    // textures belong to a different clip.
    int generation_ = 0;
    int frameIndex_ = 0;
};

} // namespace whisper
