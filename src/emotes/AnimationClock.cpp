#include "emotes/AnimationClock.h"

#include <QTimer>

#include <limits>

namespace whisper {

namespace {

// `frame` travels through the image:// URL as elapsed ms. Wrap at the largest
// multiple of the tick interval that fits in int (~24.8 days of continuous
// playback) so a very long session cannot overflow. The wrap point is not
// generally a multiple of a clip's total delay, so playback may jump by one
// frame once per period — acceptable at that horizon.
constexpr int kFrameWrapMs =
    (std::numeric_limits<int>::max() / kAnimationTickIntervalMs) * kAnimationTickIntervalMs;

AnimationClock *g_instance = nullptr;

} // namespace

AnimationClock::AnimationClock()
{
    auto *timer = new QTimer(this);
    timer->setInterval(kAnimationTickIntervalMs);
    timer->setTimerType(Qt::PreciseTimer);
    connect(timer, &QTimer::timeout, this, &AnimationClock::advance);
    timer->start();
}

AnimationClock *AnimationClock::instance()
{
    if (!g_instance) {
        // Parentless: shared with each QML engine, never deleted by one.
        g_instance = new AnimationClock();
        QObject::connect(g_instance, &QObject::destroyed, [] { g_instance = nullptr; });
    }
    return g_instance;
}

AnimationClock *AnimationClock::create(QQmlEngine *, QJSEngine *)
{
    return instance();
}

void AnimationClock::advance()
{
    frame_ = (frame_ + kAnimationTickIntervalMs) % kFrameWrapMs;
    emit tick();
}

} // namespace whisper
