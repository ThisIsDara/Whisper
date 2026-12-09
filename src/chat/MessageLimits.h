#pragma once

// The ONE definition of "500 grapheme clusters and 2048 UTF-8 bytes" (04-02).
//
// Kick documents its chat length limit in user-perceived characters
// (grapheme clusters) AND in UTF-8 bytes. This header is the single source
// of truth: the composer's live counter, ComposeLimits (the QML singleton),
// and KickChatSource's pre-flight rejection all delegate here. There is no
// second counting loop anywhere (see 04-PATTERNS.md, MessageLimits row).
//
// Placement follows the humanizeDuration precedent in ChatSource.h: a pure,
// unit-tested free function living in a header. Qt's Grapheme boundary mode
// implements UAX #29 extended grapheme clusters (ZWJ families, flags, skin
// tone modifiers, combining marks), which TestMessageLimits pins with exact
// numbers before the counter is trusted.
//
// The two caps are INDEPENDENT: a body can be under 500 graphemes and over
// 2048 bytes (e.g. dense CJK), so withinLimits reports both and requires
// both. The server remains the final judge; this is a local pre-flight.

#include <QString>
#include <QTextBoundaryFinder>

namespace whisper {

inline constexpr int kMaxGraphemes = 500;
inline constexpr int kMaxUtf8Bytes = 2048;

// The number of user-perceived characters. Empty text is zero, never one:
// no boundary lies between the start and end of an empty string.
inline int graphemeCount(const QString &text)
{
    if (text.isEmpty()) {
        return 0;
    }
    int count = 0;
    QTextBoundaryFinder finder(QTextBoundaryFinder::Grapheme, text);
    while (finder.toNextBoundary() >= 0) {
        ++count;
    }
    return count;
}

// True when the text is within BOTH caps. The optional out-parameters report
// the exact numbers the counter rendered and the byte cap enforced; they are
// written even on a false result so a caller can explain the rejection.
inline bool withinLimits(const QString &text, int *graphemes = nullptr, int *bytes = nullptr)
{
    const int count = graphemeCount(text);
    const int encodedBytes = static_cast<int>(text.toUtf8().size());
    if (graphemes != nullptr) {
        *graphemes = count;
    }
    if (bytes != nullptr) {
        *bytes = encodedBytes;
    }
    return count <= kMaxGraphemes && encodedBytes <= kMaxUtf8Bytes;
}

} // namespace whisper
