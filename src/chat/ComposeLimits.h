#pragma once

#include "chat/MessageLimits.h"

#include <QObject>
#include <QString>
#include <QtQml/qqmlregistration.h>

#include <QJSEngine>
#include <QQmlEngine>

namespace whisper {

// 04-02 Task 2: the QML face of MessageLimits. A QML singleton so the
// composer's counter, its over-limit flag, and the byte refusal all read the
// SAME caps and the SAME counting function as KickChatSource's pre-flight.
//
// Every invokable delegates to the pure helpers in MessageLimits.h — this
// class holds no counting logic of its own, so there is exactly one
// implementation of "500 graphemes and 2048 bytes" in the codebase.
//
// Cached-instance pattern copied from AnimationClock: one parentless object
// shared by every QML engine, never deleted by one.
class ComposeLimits : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(int maxGraphemes READ maxGraphemes CONSTANT)
    Q_PROPERTY(int maxUtf8Bytes READ maxUtf8Bytes CONSTANT)

public:
    static ComposeLimits *instance();
    static ComposeLimits *create(QQmlEngine *qmlEngine, QJSEngine *jsEngine);

    int maxGraphemes() const { return kMaxGraphemes; }
    int maxUtf8Bytes() const { return kMaxUtf8Bytes; }

    Q_INVOKABLE int graphemeCount(const QString &text) const;
    Q_INVOKABLE bool withinLimits(const QString &text) const;
    // True when the UTF-8 encoding alone exceeds the byte cap (the composer's
    // distinct refusal line: a body can pass the grapheme cap and still be
    // too many bytes).
    Q_INVOKABLE bool tooManyBytes(const QString &text) const;

private:
    explicit ComposeLimits();
};

} // namespace whisper
