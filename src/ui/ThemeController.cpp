#include "ui/ThemeController.h"

#include <QGuiApplication>
#include <QScreen>
#include <QSettings>

#include <cmath>

namespace whisper {

namespace {

// bg.canvas #090D14 — the floor's contrast reference. This MUST equal the
// Theme.bg.canvas token; TestChatDomain pins the exact drift-sensitive vector.
constexpr int kCanvasR = 0x09;
constexpr int kCanvasG = 0x0D;
constexpr int kCanvasB = 0x14;
constexpr double kMinimumContrast = 4.5;

double srgbToLinear(double c)
{
    // WCAG 2.x sRGB linearization.
    return c <= 0.03928 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}

double linearToSrgb(double l)
{
    return l <= 0.0031308 ? l * 12.92 : 1.055 * std::pow(l, 1.0 / 2.4) - 0.055;
}

double relativeLuminance(const QColor &color)
{
    return 0.2126 * srgbToLinear(color.redF()) + 0.7152 * srgbToLinear(color.greenF())
         + 0.0722 * srgbToLinear(color.blueF());
}

QColor canvasColor()
{
    return QColor(kCanvasR, kCanvasG, kCanvasB);
}

} // namespace

namespace {
ThemeController *g_instance = nullptr;
}

ThemeController *ThemeController::instance()
{
    if (!g_instance) {
        g_instance = new ThemeController(); // parentless: shared with the QML engine
        // The QML engine takes ownership of the singleton handed to it via
        // create() and deletes it when the engine dies (Qt 6 QML_SINGLETON
        // documented ownership). Keep the cache truthful when that happens:
        // a post-teardown instance() then legitimately re-creates a fresh
        // throwaway object instead of handing out freed memory.
        QObject::connect(g_instance, &QObject::destroyed, [] {
            g_instance = nullptr;
        });
    }
    return g_instance;
}

ThemeController *ThemeController::create(QQmlEngine *qmlEngine, QJSEngine *jsEngine)
{
    Q_UNUSED(qmlEngine)
    Q_UNUSED(jsEngine)
    return instance();
}

ThemeController::ThemeController()
{
    QSettings settings;

    const QString geometry =
        settings.value(QStringLiteral("window/geometry")).toString();
    const QStringList parts = geometry.split(u',');
    if (parts.size() == 4) {
        bool okX = false, okY = false, okW = false, okH = false;
        const int x = parts.at(0).toInt(&okX);
        const int y = parts.at(1).toInt(&okY);
        const int w = parts.at(2).toInt(&okW);
        const int h = parts.at(3).toInt(&okH);
        if (okX && okY && okW && okH && w > 0 && h > 0) {
            // WR-01: a frame saved on a monitor that is no longer attached
            // must not relaunch the window into invisible space. The pure
            // clamp is the testable seam; this constructor is the one place
            // that reads the CURRENT screen set and feeds it in.
            QList<QRect> attached;
            const QList<QScreen *> screens = QGuiApplication::screens();
            attached.reserve(screens.size());
            for (QScreen *screen : screens) {
                if (screen) {
                    attached.append(screen->availableGeometry());
                }
            }
            const QRect restored = validateWindowGeometry(
                QRect(x, y, w, h), attached,
                QRect(windowX_, windowY_, windowWidth_, windowHeight_));
            windowX_ = restored.x();
            windowY_ = restored.y();
            windowWidth_ = restored.width();
            windowHeight_ = restored.height();
        }
    }

    const QString visibility =
        settings.value(QStringLiteral("window/visibility")).toString();
    if (visibility == QStringLiteral("maximized") || visibility == QStringLiteral("normal")) {
        windowVisibility_ = visibility;
    }

    lastChannelSlug_ = settings.value(QStringLiteral("lastChannel/slug")).toString();
}

double ThemeController::contrastRatio(const QColor &color, const QColor &background)
{
    const double l1 = relativeLuminance(color);
    const double l2 = relativeLuminance(background);
    const double lighter = l1 > l2 ? l1 : l2;
    const double darker = l1 > l2 ? l2 : l1;
    return (lighter + 0.05) / (darker + 0.05);
}

QColor ThemeController::floorIdentityColor(const QColor &color)
{
    const QColor canvas = canvasColor();

    if (contrastRatio(color, canvas) >= kMinimumContrast) {
        return color;
    }

    // Blend toward white in +10% linear steps; the chromatic direction in
    // linear space is unchanged, so hue is preserved while lightness rises.
    double r = srgbToLinear(color.redF());
    double g = srgbToLinear(color.greenF());
    double b = srgbToLinear(color.blueF());
    const double alpha = color.alphaF();

    for (int step = 0; step < 64; ++step) { // termination guard
        r += 0.1 * (1.0 - r);
        g += 0.1 * (1.0 - g);
        b += 0.1 * (1.0 - b);

        const QColor candidate = QColor::fromRgbF(linearToSrgb(r), linearToSrgb(g),
                                                   linearToSrgb(b), alpha);
        if (contrastRatio(candidate, canvas) >= kMinimumContrast) {
            return candidate;
        }
    }
    return QColor::fromRgbF(1.0, 1.0, 1.0, alpha);
}

QRect ThemeController::validateWindowGeometry(const QRect &frame,
                                              const QList<QRect> &screens,
                                              const QRect &fallback)
{
    // An empty or degenerate frame is never a restore candidate.
    if (frame.isEmpty() || frame.width() <= 0 || frame.height() <= 0) {
        return fallback;
    }
    // A frame is restorable only when some attached screen shows at least
    // an 80x32 patch of it. Anything smaller is an unusable sliver — the
    // window would reopen effectively invisible (the detached-monitor bug).
    for (const QRect &screen : screens) {
        const QRect visible = frame.intersected(screen);
        if (visible.width() >= 80 && visible.height() >= 32) {
            return frame;
        }
    }
    // No attached screen (or none with a visible patch): keep the defaults.
    return fallback;
}

void ThemeController::saveWindowGeometry(int x, int y, int width, int height,
                                        const QString &visibility)
{
    QSettings settings;
    // WR-01: only a normal-state frame is a valid "restore me here"
    // geometry — a maximized quit preserves the previously stored normal
    // geometry instead of overwriting it with the maximized frame, so
    // restore-then-unmaximize yields the remembered normal window, not an
    // oversized screen-filling one.
    if (visibility == QStringLiteral("normal")) {
        settings.setValue(QStringLiteral("window/geometry"),
                          QString("%1,%2,%3,%4").arg(x).arg(y).arg(width).arg(height));
    }
    // The visibility tag itself stays unconditional: relaunch still
    // maximizes when the last quit was maximized.
    settings.setValue(QStringLiteral("window/visibility"), visibility);
}

void ThemeController::saveLastChannel(const QString &slug)
{
    QSettings settings;
    settings.setValue(QStringLiteral("lastChannel/slug"), slug);
}

bool ThemeController::rawFramesEnabled() const
{
    // D-17: absent key = false — the corpus never turns itself on.
    QSettings settings;
    return settings.value(QStringLiteral("rawFrames/enabled"), false).toBool();
}

void ThemeController::setRawFramesEnabled(bool enabled)
{
    {
        QSettings settings;
        settings.setValue(QStringLiteral("rawFrames/enabled"), enabled);
    }
    Q_EMIT rawFramesEnabledChanged(enabled);
}

void ThemeController::noteRawFramesFailure()
{
    // The sink could not start with the setting on: persist the honest
    // off (a relaunch must not retry a read-only dir silently forever)
    // and notify — the switch initializes from the property.
    {
        QSettings settings;
        settings.setValue(QStringLiteral("rawFrames/enabled"), false);
    }
    Q_EMIT rawFramesEnabledChanged(false);
}

void ThemeController::syncNow()
{
    QSettings settings;
    settings.sync();
}

} // namespace whisper
