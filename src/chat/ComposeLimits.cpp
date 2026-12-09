#include "chat/ComposeLimits.h"

namespace whisper {

namespace {

ComposeLimits *g_instance = nullptr;

} // namespace

ComposeLimits::ComposeLimits() = default;

ComposeLimits *ComposeLimits::instance()
{
    if (!g_instance) {
        // Parentless: shared with each QML engine, never deleted by one.
        g_instance = new ComposeLimits();
        QObject::connect(g_instance, &QObject::destroyed, [] { g_instance = nullptr; });
    }
    return g_instance;
}

ComposeLimits *ComposeLimits::create(QQmlEngine *, QJSEngine *)
{
    return instance();
}

int ComposeLimits::graphemeCount(const QString &text) const
{
    // Qualified: the member name shadows the free function inside this class.
    return whisper::graphemeCount(text);
}

bool ComposeLimits::withinLimits(const QString &text) const
{
    return whisper::withinLimits(text);
}

bool ComposeLimits::tooManyBytes(const QString &text) const
{
    // The byte count comes from the ONE helper via its out-parameter; no
    // second encoding loop lives here.
    int bytes = 0;
    whisper::withinLimits(text, nullptr, &bytes);
    return bytes > kMaxUtf8Bytes;
}

} // namespace whisper
