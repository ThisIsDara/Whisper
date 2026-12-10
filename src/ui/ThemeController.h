#pragma once

#include <QColor>
#include <QList>
#include <QObject>
#include <QJSEngine>
#include <QRect>
#include <QQmlEngine>
#include <QString>
#include <QtQml/qqmlregistration.h>

namespace whisper {

// QML singleton (Theme) + settings I/O + the identity-color luminance floor.
// The controller holds no UI state of its own — reopening logic lives in
// Application / Main.qml; this class is pure persistence plus a pure render
// helper (D-04).
class ThemeController : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    // Restored-on-launch geometry (read-once bindings; saves go through
    // saveWindowGeometry). Defaults give the 440x700 default window.
    Q_PROPERTY(int windowX READ windowX CONSTANT)
    Q_PROPERTY(int windowY READ windowY CONSTANT)
    Q_PROPERTY(int windowWidth READ windowWidth CONSTANT)
    Q_PROPERTY(int windowHeight READ windowHeight CONSTANT)
    Q_PROPERTY(QString windowVisibility READ windowVisibility CONSTANT)
    Q_PROPERTY(QString lastChannelSlug READ lastChannelSlug CONSTANT)

public:
    // The instance Application wires up before the QML engine loads; the QML
    // singleton factory returns the same object. The engine OWNS what
    // create() hands it (Qt 6 QML_SINGLETON documented ownership) and
    // deletes it with itself — instance() therefore nulls its cache on
    // destroyed and re-creates on any post-teardown call.
    static ThemeController *instance();
    static ThemeController *create(QQmlEngine *qmlEngine, QJSEngine *jsEngine);

    // WCAG relative-luminance helpers — pure, unit-tested.
    static double contrastRatio(const QColor &color, const QColor &background);

    // D-04 luminance floor: if contrast vs bg.canvas #121212 is below 4.5:1,
    // blend toward white in +10% linear steps until >= 4.5:1. Hue untouched;
    // white tops out ~15.9:1 so termination is guaranteed.
    static QColor floorIdentityColor(const QColor &color);

    // WR-01: pure restore clamp. A stored frame is kept only when its
    // intersection with some attached screen is at least 80x32 visible;
    // otherwise `fallback` (the 120,120,440,700 defaults) wins. Pure — no
    // QGuiApplication access — so the gui-less suite can drive it with
    // synthetic screen rects.
    static QRect validateWindowGeometry(const QRect &frame, const QList<QRect> &screens,
                                        const QRect &fallback);

    // QSettings-backed writers (org/app names are set in main()).
    Q_INVOKABLE void saveWindowGeometry(int x, int y, int width, int height,
                                        const QString &visibility);
    Q_INVOKABLE void saveLastChannel(const QString &slug);

    // Flushes settings at teardown (Application calls this last). Static: it
    // touches no instance state, and the engine-owned singleton may already be
    // destroyed by the time Application's teardown runs — constructing a
    // throwaway instance just to flush must not be required (audit #12).
    static void syncNow();

    int windowX() const { return windowX_; }
    int windowY() const { return windowY_; }
    int windowWidth() const { return windowWidth_; }
    int windowHeight() const { return windowHeight_; }
    QString windowVisibility() const { return windowVisibility_; }
    QString lastChannelSlug() const { return lastChannelSlug_; }

private:
    explicit ThemeController();

    int windowX_ = 120;
    int windowY_ = 120;
    int windowWidth_ = 440;
    int windowHeight_ = 700;
    QString windowVisibility_ = QStringLiteral("normal");
    QString lastChannelSlug_;
};

} // namespace whisper
