#include "emotes/EmoteItem.h"

#include "emotes/AnimationClock.h"

#include <QHash>
#include <QImage>
#include <QSGSimpleTextureNode>
#include <QSGTexture>
#include <QQuickWindow>

#include <limits>

namespace whisper {

namespace {

// One node per emote item, holding the uploaded texture for every frame that
// has been shown. Reusing them means a 30-120 frame clip uploads each texture
// once and then only swaps which one is drawn — no per-frame allocation, and
// never a frame with no texture.
class EmoteNode : public QSGNode
{
public:
    QSGSimpleTextureNode *draw = nullptr;
    QHash<int, QSGTexture *> textures;
    // Last-drawn clock per cached frame, so a long clip can drop the textures
    // it has not shown recently instead of uploading every frame it cycles.
    QHash<int, quint64> textureUse;
    quint64 useClock = 0;
    int generation = -1;

    ~EmoteNode() override
    {
        // `draw` is deleted by QSGNode's own destructor. We only own the
        // cached textures (setOwnsTexture(false)); drop those references here.
        qDeleteAll(textures);
    }
};

// A chat row can hold a 240-frame emote; keeping every drawn frame as a GPU
// texture multiplies that by every animated emote on screen. Retain the
// recently drawn window (and the frame currently bound) and re-upload the
// rest on demand.
constexpr int kMaxLiveTextures = 64;

void pruneTextures(EmoteNode *node, int keepFrame)
{
    while (node->textures.size() > kMaxLiveTextures) {
        int victim = -1;
        quint64 oldest = std::numeric_limits<quint64>::max();
        for (auto it = node->textureUse.cbegin(); it != node->textureUse.cend(); ++it) {
            if (it.key() == keepFrame) {
                continue;
            }
            if (it.value() < oldest) {
                oldest = it.value();
                victim = it.key();
            }
        }
        if (victim < 0) {
            return;
        }
        if (QSGTexture *texture = node->textures.take(victim)) {
            delete texture;
        }
        node->textureUse.remove(victim);
    }
}

EmoteFrameStore *g_store = nullptr;

} // namespace

EmoteItem::EmoteItem(QQuickItem *parent)
    : QQuickItem(parent)
{
    // Without ItemHasContents no updatePaintNode() is ever called.
    setFlag(QQuickItem::ItemHasContents, true);
    setImplicitWidth(28);
    setImplicitHeight(28);

    // The singleton owns one timer for every emote; the item never makes its
    // own. Creating it here also makes a static-only chat tick harmlessly.
    connect(AnimationClock::instance(), &AnimationClock::tick, this, &EmoteItem::onTick);

    // 05-07 (D5-19): a display preference can scale the emote's laid-out
    // height at runtime. The aspect-derived implicit width must follow, or a
    // larger emote would keep its old box and clip. Recompute on every height
    // change; the base below is the actual height, not the 28px default.
    connect(this, &QQuickItem::heightChanged, this, [this] { updateImplicitWidth(); });
}

EmoteItem::~EmoteItem() = default;

void EmoteItem::setSharedStore(EmoteFrameStore *store)
{
    g_store = store;
}

void EmoteItem::setEmoteKey(const QString &key)
{
    if (key == emoteKey_) {
        return;
    }
    emoteKey_ = key;
    Q_EMIT emoteKeyChanged();
    reloadClip();
}

void EmoteItem::componentComplete()
{
    QQuickItem::componentComplete();
    attachStore();
    reloadClip();
}

void EmoteItem::attachStore()
{
    if (storeAttached_) {
        return;
    }
    store_ = g_store;
    storeAttached_ = true;
}

void EmoteItem::updateImplicitWidth()
{
    // Before a frame exists the item is a square so the alt text has a box.
    // 05-07: the laid-out height is the size authority (the delegate binds it
    // from the user's scale preference); implicitHeight is only the fallback.
    const qreal base = height() > 0 ? height()
                      : (implicitHeight() > 0 ? implicitHeight() : 28.0);
    if (frames_.isEmpty()) {
        setImplicitWidth(base);
        return;
    }
    const QSizeF source = frames_.constFirst().image.size();
    if (source.height() <= 0) {
        setImplicitWidth(base);
        return;
    }
    // 03.4: height drives size. The chat shows an emote at a fixed height and
    // lets the width follow the picture (a 96x21 emote is wide, not tiny),
    // which is what every Kick/Twitch client does.
    const qreal aspect = qBound(0.25, source.width() / source.height(), 8.0);
    setImplicitWidth(qRound(base * aspect));
}

void EmoteItem::reloadClip()
{
    attachStore();

    const bool hadFrame = hasFrame();

    frames_.clear();
    ++generation_;
    updateImplicitWidth();
    if (frameIndex_ != 0) {
        frameIndex_ = 0;
        Q_EMIT frameIndexChanged();
    }

    const QVector<EmoteFrame> *clip =
        (store_ && !emoteKey_.isEmpty()) ? store_->clip(emoteKey_) : nullptr;
    if (clip) {
        adoptClip(*clip);
    } else if (store_ && !emoteKey_.isEmpty()) {
        // Nothing in hand yet: start the decode, then let onTick() pick it up.
        store_->requestClip(emoteKey_);
    }

    if (hadFrame != hasFrame()) {
        Q_EMIT hasFrameChanged();
    }
    update();
}

void EmoteItem::adoptClip(const QVector<EmoteFrame> &clip)
{
    frames_ = clip; // QImage is implicitly shared: this does not copy pixels
    ++generation_;  // invalidates the node's cached textures for the old clip
    updateImplicitWidth();

    if (frameIndex_ >= frames_.size()) {
        frameIndex_ = 0;
        Q_EMIT frameIndexChanged();
    }

    update();
}

void EmoteItem::onTick()
{
    if (frames_.isEmpty()) {
        if (!store_ || emoteKey_.isEmpty()) {
            return;
        }
        const QVector<EmoteFrame> *clip = store_->clip(emoteKey_);
        if (!clip) {
            return; // still decoding (or permanently undecodable)
        }
        const bool hadFrame = hasFrame();
        adoptClip(*clip);
        if (hadFrame != hasFrame()) {
            Q_EMIT hasFrameChanged();
        }
        return;
    }

    if (frames_.size() <= 1) {
        return; // a static clip holds its single frame
    }

    const int index = FrameCache::frameAt(frames_, AnimationClock::instance()->frame());
    if (index == frameIndex_) {
        return;
    }
    frameIndex_ = index;
    Q_EMIT frameIndexChanged();
    update();
}

QSGNode *EmoteItem::updatePaintNode(QSGNode *oldNode, UpdatePaintNodeData *)
{
    auto *node = static_cast<EmoteNode *>(oldNode);
    if (!node) {
        node = new EmoteNode;
        node->draw = new QSGSimpleTextureNode;
        node->draw->setFiltering(QSGTexture::Linear);
        node->draw->setOwnsTexture(false);
        // Deliberately NOT appended yet: a texture node must hold a texture
        // before it enters the scene graph, and there is none on creation.
    }

    if (node->generation != generation_) {
        // A different clip (or a re-decode): index N no longer means the same
        // picture, so every cached texture must go. Detach the draw node first
        // — otherwise it would render against a texture we are about to free.
        if (node->draw->parent() == node) {
            node->removeChildNode(node->draw);
        }
        qDeleteAll(node->textures);
        node->textures.clear();
        node->textureUse.clear();
        node->generation = generation_;
    }

    const bool haveFrame = !frames_.isEmpty() && frameIndex_ >= 0
                           && frameIndex_ < frames_.size() && width() > 0
                           && height() > 0 && window() != nullptr;
    if (!haveFrame) {
        // No frame to paint: leave the draw node detached so the item simply
        // contributes nothing (the QML alt text is the visible fallback).
        if (node->draw->parent() == node) {
            node->removeChildNode(node->draw);
        }
        return node;
    }

    QSGTexture *texture = node->textures.value(frameIndex_, nullptr);
    if (!texture) {
        texture = window()->createTextureFromImage(frames_.at(frameIndex_).image);
        if (!texture) {
            if (node->draw->parent() == node) {
                node->removeChildNode(node->draw);
            }
            return node;
        }
        node->textures.insert(frameIndex_, texture);
    }
    node->textureUse.insert(frameIndex_, ++node->useClock);

    // setTexture() must precede setRect(): both touch the material, and
    // setRect() samples the current texture's size. The pointer is always
    // non-null here (setTexture(nullptr) would dereference null).
    node->draw->setTexture(texture);
    pruneTextures(node, frameIndex_);

    // Preserve the emote's aspect ratio inside the laid-out cell, like the
    // Image.PreserveAspectFit the delegate used before.
    QRectF target = boundingRect();
    const QSizeF source = frames_.at(frameIndex_).image.size();
    if (source.width() > 0 && source.height() > 0 && target.isValid()) {
        const qreal scale = qMin(target.width() / source.width(),
                                 target.height() / source.height());
        const QSizeF drawn = source * scale;
        target = QRectF(target.center().x() - drawn.width() / 2,
                        target.center().y() - drawn.height() / 2,
                        drawn.width(), drawn.height());
    }
    node->draw->setRect(target);

    if (node->draw->parent() != node) {
        node->appendChildNode(node->draw);
    }
    return node;
}

} // namespace whisper
