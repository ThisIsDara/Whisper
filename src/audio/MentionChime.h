#pragma once

// 05-05 (MENT-01): the mention alert sound service.
//
// One bundled, project-generated WAV is the default and the fallback; a
// validated custom WAV replaces it and its selection is kept truthful:
//
//   * a custom choice is only active after its bytes decode AND the injected
//     persistence callback confirms the fixed app-owned path was stored;
//   * a rejected or failed choice leaves the previous selection, the previous
//     installed file and the stored key untouched — never a silent success;
//   * choose/remove preflight the fixed destination as absent, present-empty,
//     or present-nonempty; unreadable data is never represented by empty bytes;
//   * choose refuses an unreadable prior before mutation. Remove preserves one
//     in a verified `mention-custom.wav.quarantine-*` sibling before clearing;
//   * readable priors are staged and read back in the fixed app-owned
//     `mention-custom.wav.rollback-backup` before destination mutation; the
//     backup is removed only after a verified commit or verified rollback;
//   * every rollback is read back and compared. A failed restore retains the
//     exact backup or quarantine, returns `fileChangeFailedError`, emits no
//     selectionChanged, and leaves an explicit uncertain-selection error rather
//     than claiming the prior sound is safe;
//   * a missing or undecodable stored path selects the bundled chime and
//     reports `usingBundledFallback` instead of pretending the custom file is
//     playing.
//
// Playback is vendored miniaudio over WASAPI (D5-14: never Qt Multimedia,
// never FFmpeg). The engine is created only when a chime actually plays, and
// it returns to idle 30 seconds after the last one. Decoded voices are built
// once per selection, so a chime never pays a decode cost.
//
// This class does NOT own persistence and never includes AppSettings: Plan 20
// binds `setPathCommitCallback` / `setClearCommitCallback` to the settings
// store. With no callbacks bound, choose/remove fail closed before touching
// the filesystem.
//
// The destination is fixed: `<soundDirectory>/mention-custom.wav`, where
// `soundDirectory` defaults to QStandardPaths::AppDataLocation + "/sounds".
// A caller-supplied filename is never used as a destination path.

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QVariantMap>

#include <functional>
#include <memory>

namespace whisper {

class MentionChime : public QObject
{
    Q_OBJECT

    // The fixed custom path while custom audio is active; empty otherwise.
    Q_PROPERTY(QString customSoundPath READ customSoundPath NOTIFY selectionChanged)
    Q_PROPERTY(bool usingBundledFallback READ usingBundledFallback NOTIFY selectionChanged)
    Q_PROPERTY(QString selectionError READ selectionError NOTIFY selectionChanged)
    Q_PROPERTY(int volume READ volume NOTIFY volumeChanged)

public:
    // Default sound directory: AppDataLocation/sounds (the app-owned, per-user
    // location). Tests inject a temporary directory instead.
    explicit MentionChime(QObject *parent = nullptr);
    explicit MentionChime(const QString &soundDirectory, QObject *parent = nullptr);
    ~MentionChime() override;

    MentionChime(const MentionChime &) = delete;
    MentionChime &operator=(const MentionChime &) = delete;

    // --- the asset/path contract ---------------------------------------
    // ":/sounds/mention.wav" is registered by CMake in every target that
    // compiles this class.
    static QString bundledResourcePath();
    static QString customFileName();     // "mention-custom.wav"
    static QString backendVersion();     // the vendored miniaudio version

    // Validates RIFF/WAVE structure, supported PCM/float format, a bounded
    // duration, and an actual decode with the vendored decoder. Never touches
    // the filesystem and never creates an audio device.
    static bool validateWav(const QByteArray &bytes, QString *reason = nullptr);

    // Plays the active selection. Returns false when no bytes are loaded, no
    // device can be opened, or the engine refuses to start; it never blocks
    // the caller and never throws.
    Q_INVOKABLE bool play();
    Q_INVOKABLE bool preview() { return play(); }

    // Choose/remove return exactly: committed (bool), installedPath (the fixed
    // path on a successful choose, empty on removal) and error (fixed
    // vocabulary, empty on success).
    Q_INVOKABLE QVariantMap chooseSoundFile(const QString &sourcePath);
    Q_INVOKABLE QVariantMap removeCustomSound();

    // Loads a stored selection at startup. Returns true when the custom file
    // is active; false when the bundled chime is active because the stored
    // path was empty, missing, not the fixed destination, or undecodable.
    Q_INVOKABLE bool setCustomSoundPath(const QString &storedPath);

    int volume() const;
    // 0..100 maps to miniaudio's volume; 0 is an audible mute, never a
    // disabled alert. Out-of-range input is rejected (not clamped).
    Q_INVOKABLE bool setVolume(int volume);

    QString customSoundPath() const;
    QString installedCustomPath() const;
    bool usingBundledFallback() const;
    QString selectionError() const;

    // Injected persistence. `commitPath` receives the fixed installed path;
    // `clearCommit` asks the store to remove the key. Neither is called until
    // the file transaction has succeeded; a false return rolls the whole
    // transaction back.
    void setPathCommitCallback(std::function<bool(const QString &)> callback);
    void setClearCommitCallback(std::function<bool()> callback);

    // Fixed error vocabulary shared with the Settings row and tests.
    static QString invalidSoundError();
    static QString fileChangeFailedError();
    static QString saveFailedError();

signals:
    void selectionChanged();
    void volumeChanged(int volume);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace whisper
