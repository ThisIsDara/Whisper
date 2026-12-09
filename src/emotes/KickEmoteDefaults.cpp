#include "emotes/KickEmoteDefaults.h"

#include "emotes/EmoteRepository.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>

namespace whisper::KickEmoteDefaults {

namespace {

// The alias CMake gives the manifest inside the kick_default_assets resource.
constexpr auto kManifestPath = ":/kick-emotes/kick-emotes.json";

QString resourcePathFor(const QString &id)
{
    return QStringLiteral(":/kick-emotes/") + id + QStringLiteral(".webp");
}

} // namespace

QHash<QString, QString> defaultNames()
{
    QHash<QString, QString> names;

    QFile file{QLatin1String(kManifestPath)};
    if (!file.open(QIODevice::ReadOnly)) {
        return names;
    }

    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        return names;
    }

    const QJsonArray emotes = document.object().value(QStringLiteral("emotes")).toArray();
    names.reserve(emotes.size());
    for (const QJsonValue &value : emotes) {
        const QJsonObject emote = value.toObject();
        const QString id = emote.value(QStringLiteral("id")).toString();
        const QString name = emote.value(QStringLiteral("name")).toString();
        if (!EmoteRepository::isValidNativeId(id) || name.isEmpty()) {
            continue;
        }
        names.insert(id, name);
    }
    return names;
}

bool hasBundledImage(const QString &id)
{
    if (!EmoteRepository::isValidNativeId(id)) {
        return false;
    }
    return QFile::exists(resourcePathFor(id));
}

QString bundledImageUrl(const QString &id)
{
    if (!hasBundledImage(id)) {
        return {};
    }
    return QStringLiteral("qrc") + resourcePathFor(id);
}

} // namespace whisper::KickEmoteDefaults
