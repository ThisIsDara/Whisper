<p align="center">
  <img src="resources/whisper.png" width="96" alt="Whisper icon">
</p>
<p align="center">
  <img src="https://img.shields.io/badge/release-v0.5.9-blue" alt="Release v0.5.9">
  <img src="https://img.shields.io/badge/Qt-6.12-green" alt="Qt 6.12">
  <img src="https://img.shields.io/badge/platform-Windows%2010%2F11-blue" alt="Platform: Windows 10/11">
  <a href="https://github.com/ThisIsDara"><img src="https://img.shields.io/badge/profile-ThisIsDara-blue?style=flat" alt="Profile: ThisIsDara"></a>
</p>

# Whisper

A native chat client for [kick.com](https://kick.com). C++ with Qt 6 and QML — no
embedded browser, no Electron.

## Features

### Live chat

Open any Kick channel and watch chat as it happens. Messages keep their place: the
view stays pinned to the newest line until you scroll up, and catches up again when
you return.

### Emotes

Kick's own emotes and 7TV's channel and global sets, animated WebP included, rendered
the way they look on the web. Kick's built-in Global and Emojis emotes ship with the
app, so the picker is ready on first launch.

### Tabs

Keep several channels open side by side, with unread badges and optional restore on
launch. `Ctrl+1`…`Ctrl+9` switch between them.

### Sending

Type a message, or start an emote name with `:` and pick it from the same picker you
browse with — channel aliases included. `Tab` accepts the highlighted suggestion, and
also completes the emote name you are already typing. Start a word with `@` to mention
a chatter from the channel — recent names appear as you type, `Tab`/`Enter` inserts.

### Moderation

Delete a message, time out, ban, or unban, when you sign in with an account that has
the permissions. Role badges, coloured names, replies and pinned messages are all
shown inline.

### User profiles

Click an author to open their detached user window: a frameless, charcoal-and-green
panel with moderation controls and their history in order. The `U` shortcut opens the
lighter in-pane card instead.

### Alerts and settings

Mention alerts you can point at your own sound file and volume, plus a settings window
for chat font size, timestamps, emote scale and the default moderation timeout.

> Chat text is selectable and copyable, and the window resizes without clipping it.
> There is no embedded video player — this is a chat client, and v1 keeps it that way.


## Build from source

Requirements:

- Windows 10/11 x64
- Qt **6.12.0** MinGW 64-bit (Qt Quick, Quick Controls 2, WebSockets, SVG, Image
  Formats)
- MinGW-w64 13.1, CMake 3.22+ and Ninja (bundled with the Qt installer)

```powershell
cmake --preset default          # configure
cmake --build --preset default  # build
ctest --preset default          # run the C++ and QML suites
```

The shipped `CMakePresets.json` expects Qt at `C:\Qt\6.12.0\mingw_64` and the
toolchain at `C:\Qt\Tools\mingw1310_64` — the layout the Qt online installer produces.
Running `build\Whisper.exe` directly needs Qt's DLLs beside it, so launch it from Qt
Creator or deploy it with `windeployqt`. The bundled
[`.github/scripts/install-qt-kit.py`](.github/scripts/install-qt-kit.py) installs the
exact kit CI uses if you would rather not run the Qt installer.

This published repository is a source-only drop, so it carries no test sources and
the test targets turn themselves off. The full development tree is where the suites
live.

## Sign-in

Watching chat needs no account. Signing in — for sending messages and moderation — goes
through a small self-hosted relay, because Kick's token exchange needs a client secret
that a distributed binary cannot keep.

Released binaries are built with **no Kick credentials** and point at a relay URL
(`WHISPER_PROXY_URL`). The relay holds the client id and secret and performs only
authorize, token exchange and refresh; chat stays direct between the client and Kick.
To run your own, see [`server/`](server/); to build with your own Kick application
instead, set `WHISPER_KICK_CLIENT_ID` and `WHISPER_KICK_CLIENT_SECRET` at configure
time.

## Install

Download the latest `Whisper-<version>-setup.exe` from
[Releases](https://github.com/ThisIsDara/Whisper/releases). Per-user install under
`%LOCALAPPDATA%\Programs\Whisper`, no admin rights required. Uninstalling keeps your
settings and tab list. A portable ZIP is attached to every release too.

## License

Whisper does not carry a license file yet; treat the source as all rights reserved
until one is added. Qt is used under the LGPL v3 and is redistributed as unmodified
shared libraries; miniaudio is public domain / MIT-0. Kick's badge artwork and bundled
emote stills belong to Kick and their creators and are included only to display them.
The published archives include a `THIRD-PARTY-NOTICES.txt` with the details.
