#include "audio/MentionChime.h"

#include "audio/VoiceSelection.h"
#include "miniaudio.h"

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTimer>
#include <QUuid>

#include <algorithm>
#include <memory>
#include <utility>
#include <vector>

namespace whisper {

namespace {

// The fixed, app-owned destination file name (D5-15). A caller-supplied
// filename never reaches this value.
constexpr char kCustomFileName[] = "mention-custom.wav";
constexpr char kBundledResource[] = ":/sounds/mention.wav";
constexpr char kRollbackBackupName[] = "mention-custom.wav.rollback-backup";
constexpr char kQuarantinePrefix[] = "mention-custom.wav.quarantine-";

// Bounds for a chosen file (T-05-14): the sound is preloaded into decoded
// voices, so an unbounded file would be an unbounded allocation.
constexpr qint64 kMaxSourceBytes = 8 * 1024 * 1024;
constexpr int kMaxDurationSeconds = 10;
constexpr int kIdleStopMs = 30000;
constexpr int kVoiceReapMs = 50;
constexpr int kVoiceCount = 6;

QString defaultSoundDirectory()
{
    const QString base =
        QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (base.isEmpty()) {
        return QDir::currentPath() + QStringLiteral("/sounds");
    }
    return base + QStringLiteral("/sounds");
}

quint16 readU16(const QByteArray &bytes, int offset)
{
    const auto *data = reinterpret_cast<const uchar *>(bytes.constData());
    return quint16(data[offset]) | (quint16(data[offset + 1]) << 8);
}

quint32 readU32(const QByteArray &bytes, int offset)
{
    const auto *data = reinterpret_cast<const uchar *>(bytes.constData());
    return quint32(data[offset]) | (quint32(data[offset + 1]) << 8)
        | (quint32(data[offset + 2]) << 16) | (quint32(data[offset + 3]) << 24);
}

bool readBoundedFile(const QString &path, QByteArray *bytes)
{
    const QFileInfo info(path);
    if (!info.exists() || !info.isFile() || info.size() <= 0) {
        return false;
    }
    if (info.size() > kMaxSourceBytes) {
        return false;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QByteArray data = file.read(kMaxSourceBytes + 1);
    if (data.size() > kMaxSourceBytes || data.isEmpty()) {
        return false;
    }
    *bytes = data;
    return true;
}

bool writeFileAtomically(const QString &path, const QByteArray &bytes)
{
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }
    if (file.write(bytes) != bytes.size()) {
        file.cancelWriting();
        return false;
    }
    return file.commit();
}

// QFileInfo::exists() is false for a dangling symlink. Transactions must still
// see that directory entry so they never mistake it for an absent destination.
bool pathEntryExists(const QString &path)
{
    const QFileInfo info(path);
    return info.exists() || info.isSymLink();
}

bool readExactRegularFile(const QString &path, qint64 expectedSize,
                          QByteArray *bytes)
{
    if (expectedSize < 0 || expectedSize > kMaxSourceBytes) {
        return false;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QByteArray data = file.read(kMaxSourceBytes + 1);
    if (file.error() != QFileDevice::NoError || data.size() != expectedSize) {
        return false;
    }
    const QFileInfo after(path);
    if (!after.exists() || !after.isFile() || after.isSymLink()
        || after.size() != expectedSize) {
        return false;
    }
    *bytes = data;
    return true;
}

enum class PriorState {
    Absent,
    Present,
    Unreadable,
};

struct PriorSnapshot {
    PriorState state = PriorState::Absent;
    QByteArray bytes;
    qint64 size = 0;
    bool isDir = false;
    bool isFile = false;
    bool isSymLink = false;
};

// A transaction snapshot is deliberately separate from readBoundedFile():
// zero bytes are a real present-empty prior, not an invalid or absent sound.
// Two independent reads plus a fresh stat refuse short reads and read-back
// mismatches before the caller mutates the destination.
PriorSnapshot capturePrior(const QString &path)
{
    PriorSnapshot snapshot;
    const QFileInfo info(path);
    if (!pathEntryExists(path)) {
        return snapshot;
    }

    snapshot.state = PriorState::Unreadable;
    snapshot.size = info.size();
    snapshot.isDir = info.isDir();
    snapshot.isFile = info.isFile();
    snapshot.isSymLink = info.isSymLink();
    if (!info.exists() || !info.isFile() || info.isSymLink()
        || info.size() < 0 || info.size() > kMaxSourceBytes) {
        return snapshot;
    }

    QByteArray first;
    QByteArray second;
    if (!readExactRegularFile(path, info.size(), &first)
        || !readExactRegularFile(path, info.size(), &second)
        || first != second) {
        return snapshot;
    }
    snapshot.state = PriorState::Present;
    snapshot.bytes = first;
    return snapshot;
}

bool sameEntryIdentity(const PriorSnapshot &prior, const QString &path)
{
    if (!pathEntryExists(path)) {
        return false;
    }
    const QFileInfo info(path);
    return info.isDir() == prior.isDir && info.isFile() == prior.isFile
        && info.isSymLink() == prior.isSymLink && info.size() == prior.size;
}

bool removePathVerified(const QString &path)
{
    if (!pathEntryExists(path)) {
        return true;
    }
    return QFile::remove(path) && !pathEntryExists(path);
}

bool sameReadablePrior(const PriorSnapshot &prior, const QString &path)
{
    const PriorSnapshot current = capturePrior(path);
    return current.state == prior.state
        && (prior.state != PriorState::Present || current.bytes == prior.bytes);
}

bool restoreReadablePrior(const PriorSnapshot &prior, const QString &path)
{
    if (prior.state == PriorState::Absent) {
        return removePathVerified(path);
    }
    if (prior.state != PriorState::Present
        || !writeFileAtomically(path, prior.bytes)) {
        return false;
    }
    return sameReadablePrior(prior, path);
}

bool stageRollbackBackup(const PriorSnapshot &prior, const QString &backupPath)
{
    if (prior.state == PriorState::Absent) {
        // Absence needs no byte backup, but a retained backup from an earlier
        // failed recovery must never be mistaken for this transaction's state.
        return !pathEntryExists(backupPath);
    }
    if (prior.state != PriorState::Present || pathEntryExists(backupPath)) {
        return false;
    }
    if (!writeFileAtomically(backupPath, prior.bytes)) {
        return false;
    }
    const PriorSnapshot backup = capturePrior(backupPath);
    if (backup.state == PriorState::Present && backup.bytes == prior.bytes) {
        return true;
    }
    // This path was absent before staging, so an unverifiable new backup is not
    // retained as if it were trusted recovery evidence.
    removePathVerified(backupPath);
    return false;
}

bool rollbackReadableWithBackup(const PriorSnapshot &prior, const QString &path,
                                const QString &backupPath)
{
    if (!sameReadablePrior(prior, path) && !restoreReadablePrior(prior, path)) {
        return false;
    }
    // Cleanup is part of the verified rollback. If it fails, the caller keeps
    // the backup and reports uncertainty rather than claiming a clean result.
    return removePathVerified(backupPath);
}

QString uniqueQuarantinePath(const QString &directory)
{
    for (int attempt = 0; attempt < 16; ++attempt) {
        const QString path = QDir(directory).filePath(
            QString::fromLatin1(kQuarantinePrefix)
            + QUuid::createUuid().toString(QUuid::WithoutBraces));
        if (!pathEntryExists(path)) {
            return path;
        }
    }
    return QString();
}

bool restoreQuarantinedPrior(const PriorSnapshot &prior, const QString &path,
                             const QString &quarantinePath)
{
    return QFile::rename(quarantinePath, path)
        && sameEntryIdentity(prior, path) && !pathEntryExists(quarantinePath);
}

// Reads and validates a user-chosen file. Everything here happens before any
// filesystem mutation (T-05-13).
bool readSourceWav(const QString &path, QByteArray *bytes)
{
    if (path.isEmpty()) {
        return false;
    }
    const QFileInfo info(path);
    if (!info.exists() || !info.isFile()) {
        return false;
    }
    if (info.suffix().compare(QStringLiteral("wav"), Qt::CaseInsensitive) != 0) {
        return false;
    }
    QByteArray data;
    if (!readBoundedFile(path, &data)) {
        return false;
    }
    QString reason;
    if (!MentionChime::validateWav(data, &reason)) {
        return false;
    }
    *bytes = data;
    return true;
}

} // namespace

struct MentionChime::Impl
{
    struct Voice
    {
        ma_decoder decoder{};
        ma_sound sound{};
        bool decoderReady = false;
        bool soundReady = false;
    };

    explicit Impl(QString soundDirectory)
        : directory(std::move(soundDirectory))
    {
        customPath = directory + QLatin1Char('/')
            + QString::fromLatin1(kCustomFileName);
    }

    ~Impl()
    {
        idleTimer.stop();
        voiceReaperTimer.stop();
        unloadVoices();
        if (engineReady) {
            ma_engine_uninit(&engine);
            engineReady = false;
        }
    }

    void unloadVoice(Voice &voice)
    {
        // A sound owns its decoder data source: destroy the sound first, then
        // the decoder. This runs only on the MentionChime/GUI thread.
        if (voice.soundReady) {
            ma_sound_uninit(&voice.sound);
            voice.soundReady = false;
        }
        if (voice.decoderReady) {
            ma_decoder_uninit(&voice.decoder);
            voice.decoderReady = false;
        }
    }

    void unloadVoices()
    {
        voiceReaperTimer.stop();
        for (auto &voice : voices) {
            unloadVoice(*voice);
        }
        voices.clear();
        voicesEpoch = 0;
    }

    void reapStoppedVoices()
    {
        // miniaudio end callbacks run on the audio thread and cannot uninit a
        // sound. Polling from this GUI-thread timer is the lifetime authority.
        std::erase_if(voices, [this](const std::unique_ptr<Voice> &voice) {
            if (voice->soundReady && ma_sound_is_playing(&voice->sound)) {
                return false;
            }
            unloadVoice(*voice);
            return true;
        });
        if (voices.empty()) {
            voiceReaperTimer.stop();
        }
    }

    void loadBundled()
    {
        QFile file(QString::fromLatin1(kBundledResource));
        if (!file.open(QIODevice::ReadOnly)) {
            qWarning() << "MentionChime: bundled sound resource is unavailable";
            return;
        }
        const QByteArray data = file.readAll();
        QString reason;
        if (!MentionChime::validateWav(data, &reason)) {
            qWarning() << "MentionChime: bundled sound resource is not decodable";
            return;
        }
        bundledBytes = data;
    }

    void activateCustom(const QByteArray &bytes)
    {
        unloadVoices();
        activeBytes = bytes;
        customActive = true;
        fallback = false;
        selectionError.clear();
        ++selectionEpoch;
    }

    void activateBundled(bool asFallback)
    {
        unloadVoices();
        activeBytes = bundledBytes;
        customActive = false;
        fallback = asFallback;
        selectionError.clear();
        ++selectionEpoch;
    }

    void restoreSelection(const QByteArray &bytes, bool wasCustom, bool wasFallback,
                          const QString &priorError)
    {
        unloadVoices();
        activeBytes = bytes;
        customActive = wasCustom;
        fallback = wasFallback;
        selectionError = priorError;
        ++selectionEpoch;
    }

    void markSelectionUncertain()
    {
        unloadVoices();
        activeBytes.clear();
        customActive = false;
        fallback = true;
        selectionError = MentionChime::fileChangeFailedError();
        ++selectionEpoch;
    }

    bool ensureEngine()
    {
        if (engineReady) {
            return true;
        }
        ma_engine_config config = ma_engine_config_init();
        // The device is only started when a chime actually plays.
        config.noAutoStart = MA_TRUE;
        if (ma_engine_init(&config, &engine) != MA_SUCCESS) {
            // No audio device (or no WASAPI): alerts stay functional, the
            // chime is simply silent. Never log caller paths (T-05-15).
            qWarning() << "MentionChime: no audio device available for alerts";
            return false;
        }
        engineReady = true;
        return true;
    }

    bool createVoice()
    {
        auto voice = std::make_unique<Voice>();
        ma_decoder_config decoderConfig =
            ma_decoder_config_init(ma_format_f32, 0, 44100);
        decoderConfig.encodingFormat = ma_encoding_format_wav;
        // Decode during load and never per chime; NO_SPATIALIZATION keeps the
        // perceived volume at the volume the user set.
        const ma_uint32 soundFlags = MA_SOUND_FLAG_DECODE | MA_SOUND_FLAG_NO_PITCH
            | MA_SOUND_FLAG_NO_SPATIALIZATION;

        if (ma_decoder_init_memory(activeBytes.constData(),
                                   size_t(activeBytes.size()), &decoderConfig,
                                   &voice->decoder)
            != MA_SUCCESS) {
            qWarning() << "MentionChime: active sound could not be decoded";
            return false;
        }
        voice->decoderReady = true;
        if (ma_sound_init_from_data_source(&engine, &voice->decoder, soundFlags,
                                           nullptr, &voice->sound)
            != MA_SUCCESS) {
            qWarning() << "MentionChime: sound voice could not be created";
            unloadVoice(*voice);
            return false;
        }
        voice->soundReady = true;
        voices.push_back(std::move(voice));
        if (!voiceReaperTimer.isActive()) {
            voiceReaperTimer.start();
        }
        return true;
    }

    bool ensureVoices()
    {
        if (!engineReady || activeBytes.isEmpty()) {
            return false;
        }
        if (!voices.empty() && voicesEpoch == selectionEpoch) {
            return true;
        }
        unloadVoices();

        for (int i = 0; i < kVoiceCount; ++i) {
            if (!createVoice()) {
                unloadVoices();
                return false;
            }
        }
        voicesEpoch = selectionEpoch;
        return true;
    }

    QString directory;
    QString customPath;
    QByteArray bundledBytes;
    QByteArray activeBytes;
    bool customActive = false;
    bool fallback = false;
    QString selectionError;
    int volume = 70;

    QTimer idleTimer;
    QTimer voiceReaperTimer;
    ma_engine engine{};
    bool engineReady = false;

    std::vector<std::unique_ptr<Voice>> voices;
    quint64 selectionEpoch = 0;
    quint64 voicesEpoch = 0;

    std::function<bool(const QString &)> commitPath;
    std::function<bool()> clearCommit;
};

MentionChime::MentionChime(QObject *parent)
    : MentionChime(defaultSoundDirectory(), parent)
{
}

MentionChime::MentionChime(const QString &soundDirectory, QObject *parent)
    : QObject(parent)
    , impl_(std::make_unique<Impl>(
          QDir::cleanPath(soundDirectory.isEmpty() ? defaultSoundDirectory()
                                                   : soundDirectory)))
{
    impl_->idleTimer.setSingleShot(true);
    impl_->idleTimer.setInterval(kIdleStopMs);
    connect(&impl_->idleTimer, &QTimer::timeout, this, [this] {
        if (impl_->engineReady) {
            ma_engine_stop(&impl_->engine);
        }
    });
    impl_->voiceReaperTimer.setInterval(kVoiceReapMs);
    connect(&impl_->voiceReaperTimer, &QTimer::timeout, this, [this] {
        impl_->reapStoppedVoices();
    });
    impl_->loadBundled();
    impl_->activateBundled(false);
}

MentionChime::~MentionChime() = default;

QString MentionChime::bundledResourcePath()
{
    return QString::fromLatin1(kBundledResource);
}

QString MentionChime::customFileName()
{
    return QString::fromLatin1(kCustomFileName);
}

QString MentionChime::backendVersion()
{
    return QString::fromLatin1(ma_version_string());
}

bool MentionChime::validateWav(const QByteArray &bytes, QString *reason)
{
    const auto fail = [reason](const char *why) {
        if (reason != nullptr) {
            *reason = QString::fromLatin1(why);
        }
        return false;
    };

    if (bytes.size() < 44) {
        return fail("truncated");
    }
    if (bytes.left(4) != QByteArrayLiteral("RIFF")) {
        return fail("not-riff");
    }
    if (bytes.mid(8, 4) != QByteArrayLiteral("WAVE")) {
        return fail("not-wave");
    }
    // The declared RIFF payload must actually exist: a header that promises
    // more bytes than the buffer holds is a truncated file.
    const qint64 riffPayload = qint64(readU32(bytes, 4));
    if (riffPayload + 8 > bytes.size()) {
        return fail("truncated");
    }

    bool haveFmt = false;
    quint16 format = 0;
    quint16 channels = 0;
    quint16 bits = 0;
    quint32 sampleRate = 0;
    qint64 dataBytes = -1;

    int offset = 12;
    while (offset + 8 <= bytes.size()) {
        const QByteArray id = bytes.mid(offset, 4);
        const qint64 chunkSize = qint64(readU32(bytes, offset + 4));
        if (chunkSize < 0 || offset + 8 + chunkSize > bytes.size()) {
            return fail("truncated");
        }
        if (id == QByteArrayLiteral("fmt ") && chunkSize >= 16) {
            format = readU16(bytes, offset + 8);
            channels = readU16(bytes, offset + 10);
            sampleRate = readU32(bytes, offset + 12);
            bits = readU16(bytes, offset + 22);
            if (format == 0xFFFE && chunkSize >= 40) {
                // WAVE_FORMAT_EXTENSIBLE: the first two GUID bytes carry the
                // sub-format tag.
                format = readU16(bytes, offset + 8 + 24);
            }
            haveFmt = true;
        } else if (id == QByteArrayLiteral("data")) {
            dataBytes = chunkSize;
        }
        offset += int(8 + chunkSize + (chunkSize & 1));
    }

    if (!haveFmt) {
        return fail("missing-fmt");
    }
    if (format != 1 && format != 3) {
        return fail("unsupported-format");
    }
    if (channels == 0 || channels > 2) {
        return fail("unsupported-channels");
    }
    if (sampleRate == 0 || sampleRate > 192000) {
        return fail("unsupported-rate");
    }
    if (bits != 8 && bits != 16 && bits != 24 && bits != 32) {
        return fail("unsupported-bits");
    }
    if (format == 3 && bits != 32) {
        return fail("unsupported-bits");
    }
    if (dataBytes <= 0 || dataBytes > bytes.size()) {
        return fail(dataBytes <= 0 ? "empty-data" : "truncated");
    }
    const qint64 frameBytes = qint64(channels) * qint64(bits / 8);
    if (frameBytes <= 0) {
        return fail("unsupported-bits");
    }
    const qint64 frames = dataBytes / frameBytes;
    if (frames <= 0) {
        return fail("empty-data");
    }
    if (frames > qint64(sampleRate) * kMaxDurationSeconds) {
        return fail("too-long");
    }

    // The header can be shaped correctly and still not decode; the vendored
    // decoder is the authority. No device is touched here.
    ma_decoder_config config = ma_decoder_config_init(ma_format_f32, 0, 44100);
    config.encodingFormat = ma_encoding_format_wav;
    ma_decoder decoder{};
    if (ma_decoder_init_memory(bytes.constData(), size_t(bytes.size()), &config,
                               &decoder)
        != MA_SUCCESS) {
        return fail("undecodable");
    }
    ma_decoder_uninit(&decoder);
    return true;
}

bool MentionChime::play()
{
    if (impl_->activeBytes.isEmpty()) {
        return false;
    }
    if (!impl_->ensureEngine()) {
        return false;
    }
    if (!impl_->ensureVoices()) {
        return false;
    }

    // Snapshot real voice state and select only an inactive slot. A burst that
    // occupies the whole pool grows by one independent voice; it never seeks,
    // restarts, truncates, or suppresses an active mention.
    auto activeFlags = std::make_unique<bool[]>(impl_->voices.size());
    for (size_t index = 0; index < impl_->voices.size(); ++index) {
        activeFlags[index] = ma_sound_is_playing(&impl_->voices[index]->sound);
    }
    auto selected = audio::selectInactiveVoice(
        std::span<const bool>(activeFlags.get(), impl_->voices.size()));
    if (!selected.has_value()) {
        if (!impl_->createVoice()) {
            return false;
        }
        selected = impl_->voices.size() - 1;
    }
    auto &voice = *impl_->voices[*selected];

    // engine_start is idempotent: after the 30s idle stop it resumes the same
    // device instead of recreating it.
    if (ma_engine_start(&impl_->engine) != MA_SUCCESS) {
        qWarning() << "MentionChime: audio engine could not start";
        return false;
    }
    impl_->idleTimer.start();
    ma_sound_seek_to_pcm_frame(&voice.sound, 0);
    ma_sound_set_volume(&voice.sound, float(impl_->volume) / 100.0f);
    if (ma_sound_start(&voice.sound) != MA_SUCCESS) {
        qWarning() << "MentionChime: sound could not start";
        return false;
    }
    return true;
}

QVariantMap MentionChime::chooseSoundFile(const QString &sourcePath)
{
    QVariantMap result;
    result.insert(QStringLiteral("committed"), false);
    result.insert(QStringLiteral("installedPath"), QString());
    result.insert(QStringLiteral("error"), QString());

    // Fail closed before any filesystem mutation: without a persistence
    // callback there is no way to make the choice durable, and pretending
    // otherwise would desynchronize the file and the stored key.
    if (!impl_->commitPath) {
        result.insert(QStringLiteral("error"), saveFailedError());
        return result;
    }

    QByteArray sourceBytes;
    if (!readSourceWav(sourcePath, &sourceBytes)) {
        result.insert(QStringLiteral("error"), invalidSoundError());
        return result;
    }

    // Preflight the fixed destination before mkpath, backup, write, callback,
    // or selection changes. Empty bytes remain a present snapshot; anything
    // unreadable is refused rather than represented by an empty rollback.
    const PriorSnapshot prior = capturePrior(impl_->customPath);
    if (prior.state == PriorState::Unreadable) {
        result.insert(QStringLiteral("error"), fileChangeFailedError());
        return result;
    }

    const QByteArray priorActive = impl_->activeBytes;
    const bool priorCustom = impl_->customActive;
    const bool priorFallback = impl_->fallback;
    const QString priorError = impl_->selectionError;

    if (!QDir().mkpath(impl_->directory)) {
        result.insert(QStringLiteral("error"), fileChangeFailedError());
        return result;
    }

    const QString backupPath =
        QDir(impl_->directory).filePath(QString::fromLatin1(kRollbackBackupName));
    if (!stageRollbackBackup(prior, backupPath)) {
        result.insert(QStringLiteral("error"), fileChangeFailedError());
        return result;
    }
    const auto rollbackWithBackup = [&] {
        return rollbackReadableWithBackup(prior, impl_->customPath, backupPath);
    };

    if (!writeFileAtomically(impl_->customPath, sourceBytes)) {
        if (!rollbackWithBackup()) {
            impl_->markSelectionUncertain();
        }
        result.insert(QStringLiteral("error"), fileChangeFailedError());
        return result;
    }
    const PriorSnapshot installed = capturePrior(impl_->customPath);
    if (installed.state != PriorState::Present || installed.bytes != sourceBytes) {
        if (!rollbackWithBackup()) {
            impl_->markSelectionUncertain();
        }
        result.insert(QStringLiteral("error"), fileChangeFailedError());
        return result;
    }

    impl_->activateCustom(sourceBytes);

    if (!impl_->commitPath(impl_->customPath)) {
        // The store refused the path: restore the previous file and selection
        // only after disk restoration has been read back and proven exact.
        if (!rollbackWithBackup()) {
            impl_->markSelectionUncertain();
            result.insert(QStringLiteral("error"), fileChangeFailedError());
            return result;
        }
        impl_->restoreSelection(priorActive, priorCustom, priorFallback, priorError);
        result.insert(QStringLiteral("error"), saveFailedError());
        return result;
    }

    if (!removePathVerified(backupPath)) {
        impl_->markSelectionUncertain();
        result.insert(QStringLiteral("error"), fileChangeFailedError());
        return result;
    }

    result.insert(QStringLiteral("committed"), true);
    result.insert(QStringLiteral("installedPath"), impl_->customPath);
    Q_EMIT selectionChanged();
    return result;
}

QVariantMap MentionChime::removeCustomSound()
{
    QVariantMap result;
    result.insert(QStringLiteral("committed"), false);
    result.insert(QStringLiteral("installedPath"), QString());
    result.insert(QStringLiteral("error"), QString());

    if (!impl_->clearCommit) {
        result.insert(QStringLiteral("error"), saveFailedError());
        return result;
    }

    const PriorSnapshot prior = capturePrior(impl_->customPath);
    const QByteArray priorActive = impl_->activeBytes;
    const bool priorCustom = impl_->customActive;
    const bool priorFallback = impl_->fallback;
    const QString priorError = impl_->selectionError;
    const QString backupPath =
        QDir(impl_->directory).filePath(QString::fromLatin1(kRollbackBackupName));

    if (prior.state == PriorState::Unreadable) {
        // A retained readable-state backup belongs to an earlier failed
        // recovery. Never clear through it or overwrite it with quarantine data.
        if (pathEntryExists(backupPath)) {
            result.insert(QStringLiteral("error"), fileChangeFailedError());
            return result;
        }

        // Never delete or rewrite data that could not be snapshotted. Move the
        // fixed entry to a unique app-owned sibling and prove both sides before
        // touching the selection or calling persistence.
        const QString quarantinePath = uniqueQuarantinePath(impl_->directory);
        if (quarantinePath.isEmpty() || !QFile::rename(impl_->customPath, quarantinePath)) {
            if (!sameEntryIdentity(prior, impl_->customPath)) {
                impl_->markSelectionUncertain();
            }
            result.insert(QStringLiteral("error"), fileChangeFailedError());
            return result;
        }
        if (pathEntryExists(impl_->customPath)
            || !sameEntryIdentity(prior, quarantinePath)) {
            const bool restored = restoreQuarantinedPrior(
                prior, impl_->customPath, quarantinePath);
            if (!restored) {
                impl_->markSelectionUncertain();
            }
            result.insert(QStringLiteral("error"), fileChangeFailedError());
            return result;
        }

        impl_->activateBundled(false);
        if (!impl_->clearCommit()) {
            if (!restoreQuarantinedPrior(prior, impl_->customPath, quarantinePath)) {
                // The exact unreadable entry remains in quarantine. Do not
                // restore or advertise the prior selection as safe.
                impl_->markSelectionUncertain();
                result.insert(QStringLiteral("error"), fileChangeFailedError());
                return result;
            }
            impl_->restoreSelection(priorActive, priorCustom, priorFallback, priorError);
            result.insert(QStringLiteral("error"), saveFailedError());
            return result;
        }

        // A successful clear intentionally retains the quarantine. It is the
        // only copy of data that could not be read safely.
        result.insert(QStringLiteral("committed"), true);
        Q_EMIT selectionChanged();
        return result;
    }

    // Readable and absent priors use exact byte/presence rollback. Stage and
    // verify the fixed backup before the only destination mutation.
    if (!stageRollbackBackup(prior, backupPath)) {
        result.insert(QStringLiteral("error"), fileChangeFailedError());
        return result;
    }
    const auto rollbackWithBackup = [&] {
        return rollbackReadableWithBackup(prior, impl_->customPath, backupPath);
    };

    // Only the fixed file is ever removed.
    if (prior.state == PriorState::Present
        && !removePathVerified(impl_->customPath)) {
        if (!rollbackWithBackup()) {
            impl_->markSelectionUncertain();
        }
        result.insert(QStringLiteral("error"), fileChangeFailedError());
        return result;
    }
    if (pathEntryExists(impl_->customPath)) {
        if (!rollbackWithBackup()) {
            impl_->markSelectionUncertain();
        }
        result.insert(QStringLiteral("error"), fileChangeFailedError());
        return result;
    }

    impl_->activateBundled(false);

    if (!impl_->clearCommit()) {
        if (!rollbackWithBackup()) {
            impl_->markSelectionUncertain();
            result.insert(QStringLiteral("error"), fileChangeFailedError());
            return result;
        }
        impl_->restoreSelection(priorActive, priorCustom, priorFallback, priorError);
        result.insert(QStringLiteral("error"), saveFailedError());
        return result;
    }

    if (!removePathVerified(backupPath)) {
        impl_->markSelectionUncertain();
        result.insert(QStringLiteral("error"), fileChangeFailedError());
        return result;
    }

    result.insert(QStringLiteral("committed"), true);
    Q_EMIT selectionChanged();
    return result;
}

bool MentionChime::setCustomSoundPath(const QString &storedPath)
{
    const QString path = storedPath.trimmed();
    bool changed = false;

    if (path.isEmpty()) {
        changed = impl_->customActive || impl_->fallback;
        impl_->activateBundled(false);
    } else if (path == impl_->customPath) {
        QByteArray bytes;
        QString reason;
        if (readBoundedFile(impl_->customPath, &bytes)
            && validateWav(bytes, &reason)) {
            const bool wasCustom = impl_->customActive && !impl_->fallback;
            impl_->activateCustom(bytes);
            changed = !wasCustom;
        } else {
            changed = impl_->customActive || !impl_->fallback;
            impl_->activateBundled(true);
        }
    } else {
        // A stored path that is not this app's fixed destination is never
        // trusted as audio input; it falls back to the bundled chime.
        changed = impl_->customActive || !impl_->fallback;
        impl_->activateBundled(true);
    }

    if (changed) {
        Q_EMIT selectionChanged();
    }
    return impl_->customActive && !impl_->fallback;
}

int MentionChime::volume() const
{
    return impl_->volume;
}

bool MentionChime::setVolume(int volume)
{
    if (volume < 0 || volume > 100) {
        return false;
    }
    if (volume == impl_->volume) {
        return true;
    }
    impl_->volume = volume;
    Q_EMIT volumeChanged(impl_->volume);
    return true;
}

QString MentionChime::customSoundPath() const
{
    return impl_->customActive ? impl_->customPath : QString();
}

QString MentionChime::installedCustomPath() const
{
    return impl_->customPath;
}

bool MentionChime::usingBundledFallback() const
{
    return impl_->fallback;
}

QString MentionChime::selectionError() const
{
    return impl_->selectionError;
}

void MentionChime::setPathCommitCallback(std::function<bool(const QString &)> callback)
{
    impl_->commitPath = std::move(callback);
}

void MentionChime::setClearCommitCallback(std::function<bool()> callback)
{
    impl_->clearCommit = std::move(callback);
}

QString MentionChime::invalidSoundError()
{
    return QStringLiteral("That file is not a valid WAV sound.");
}

QString MentionChime::fileChangeFailedError()
{
    return QStringLiteral("The sound file could not be updated.");
}

QString MentionChime::saveFailedError()
{
    return QStringLiteral("The sound selection could not be saved.");
}

} // namespace whisper
