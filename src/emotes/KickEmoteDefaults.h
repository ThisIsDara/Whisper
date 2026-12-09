#pragma once

// Kick's built-in Global and Emojis emotes, bundled at build time.
//
// The manifest (resources/kick-emotes/kick-emotes.json) and one downscaled
// still per emote are registered under :/kick-emotes by CMake. This seam is
// deliberately tiny: names feed the repository's default baseline, and the
// image helper answers a qrc URL only when the bundled file actually exists.
// A test target that compiles this file without the resource simply gets an
// empty name set and an empty image URL, so no caller must special-case it.

#include <QHash>
#include <QString>

namespace whisper::KickEmoteDefaults {

// id (digits only) -> display name, from the bundled manifest. Invalid or
// incomplete entries are dropped, exactly like a fetched Kick set.
[[nodiscard]] QHash<QString, QString> defaultNames();

// True when :/kick-emotes/<id>.webp is present in the binary.
[[nodiscard]] bool hasBundledImage(const QString &id);

// "qrc:/kick-emotes/<id>.webp" when bundled, otherwise an empty string.
[[nodiscard]] QString bundledImageUrl(const QString &id);

} // namespace whisper::KickEmoteDefaults
