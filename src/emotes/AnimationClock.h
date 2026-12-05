#pragma once

#include <QJSEngine>
#include <QObject>
#include <QQmlEngine>
#include <QtQml/qqmlregistration.h>

namespace whisper {

// ONE shared ~20 ms tick for every painted emote. A single C++ singleton owns
// the timer; EmoteItem reads `instance()->frame()` each tick to pick the clip
// frame. No delegate and no item ever creates its own Timer (RESEARCH
// Pattern 2). `frame` is ELAPSED MILLISECONDS, not a tick counter:
// FrameCache::frameAt() consumes it modulo the clip's summed QImageReader
// delays (also ms).
inline constexpr int kAnimationTickIntervalMs = 20;
class AnimationClock : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(int frame READ frame NOTIFY tick)

public:
    static AnimationClock *instance();
    static AnimationClock *create(QQmlEngine *qmlEngine, QJSEngine *jsEngine);

    int frame() const { return frame_; }

public slots:
    void advance();

signals:
    void tick();

private:
    explicit AnimationClock();

    int frame_ = 0;
};

} // namespace whisper
