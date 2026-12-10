<p align="center">
  <img src="resources/whisper.png" width="96" alt="Whisper icon">
</p>
<p align="center">
  <a href="https://github.com/ThisIsDara/Whisper/releases"><img src="https://img.shields.io/github/downloads/ThisIsDara/Whisper/total?label=downloads" alt="Total downloads"></a>
  <img src="https://img.shields.io/badge/release-v0.5.10-blue" alt="Release v0.5.10">
  <img src="https://img.shields.io/badge/platform-Windows%2010%2F11-blue" alt="Platform: Windows 10/11">
  <a href="https://github.com/ThisIsDara"><img src="https://img.shields.io/badge/profile-ThisIsDara-blue?style=flat" alt="Profile: ThisIsDara"></a>
</p>

# Whisper

A native chat client for [kick.com](https://kick.com). C++ with Qt 6 and QML — no
embedded browser, no Electron.

<p align="center">
  <img src="docs/preview.gif" width="720" alt="Whisper showing live chat, animated 7TV emotes, and a mention suggestion above the composer">
  <br>
  <sub>Live chat, animated emotes, and mention autocomplete — a 9-second loop of the app.
  <a href="docs/preview.mp4">Download the full-quality MP4</a>.</sub>
</p>

---

## What it is

Whisper is a desktop chat client for Kick, in the spirit of Chatterino for Twitch.
Open a channel, read and write chat with emotes rendered properly, keep several
channels in tabs, and moderate when you sign in — in a window that starts fast and
stays out of the way.

It is built as a personal daily-use tool first: the author is a Kick viewer,
streamer, and moderator, so the everyday loop (open, read, chat, moderate) is the
part that gets the most attention.

> Whisper is an unofficial client. It is not affiliated with or endorsed by Kick.

## Features

### Live chat

Chat arrives over Kick's WebSocket, so messages appear as they are sent. The view
pins to the newest line while you are at the bottom, and stays put when you scroll
up to read back — then catches up when you return.

Each tab reports its own state: a live dot, viewer count, and stream title, captured
when the channel was opened. Pinned messages show in a banner above the flow.

### Emotes

Kick channel emotes plus 7TV channel and global sets, including animated WebP
(clips are decoded off the UI thread and cached). Kick's built-in Global and Emojis
emotes ship with the app, so the picker is populated on first launch.

Search the picker while composing, or hover an emote in the timeline to see it full
size.

### Writing

The composer understands the shortcuts you already use:

- Type `@` and recent chatters from the channel appear; `Tab` or `Enter` inserts the
  highlighted name.
- Type `:` to open the emote picker with search, and `Tab` to accept the highlighted
  row.
- `Tab` also completes the emote name you are mid-way through typing — with or
  without the `:` — using the closest matching alias.
- `Up`/`Down` walk suggestions, `Escape` closes them, `Enter` sends.

Messages are plain text with emotes resolved to inline images; the 500-character
limit matches Kick.

### Tabs

Keep several channels open with per-tab unread badges, drag to reorder, middle-click
to close. `Ctrl+1`…`Ctrl+8` jump to a tab and `Ctrl+9` jumps to the last one. Tabs
can be restored on launch.

### Moderation and profiles

Sign in with an account that has the permissions to delete messages, time out, ban,
and unban — from the message menu or the user card. Role badges, identity colours,
replies, and pinned messages all render inline.

Click an author to open their detached user window, or press `U` for the lighter
in-pane card. Both keep the user's recent history in order.

### Alerts and settings

A mention chime with a replaceable sound file and volume, plus settings for chat
font size, timestamps, emote scale, the default moderation timeout, tab restore, and
a SOCKS5 proxy.

### Updates

Whisper checks GitHub for a newer release and shows an update bar. Nothing is
downloaded or launched without approval; the installer is verified against the
release's SHA-256 before it runs, then installs per-user and relaunches.

## Install

Download `Whisper-<version>-setup.exe` from
[Releases](https://github.com/ThisIsDara/Whisper/releases/latest). It installs under
`%LOCALAPPDATA%\Programs\Whisper` with no admin rights, and uninstalling keeps your
settings and tab list. A portable ZIP is attached to every release as well.

Requirements: Windows 10 or 11, 64-bit.

## Signing in

Reading chat needs no account. Sending messages and moderation require a Kick
sign-in, which goes through a small self-hosted relay: Kick's token exchange needs a
client secret that a distributed binary cannot keep.

Released binaries are built with **no Kick credentials** and point at a relay URL
(`WHISPER_PROXY_URL`). The relay holds the client id and secret and performs only
authorize, token exchange, and refresh — chat itself stays direct between your
client and Kick, and credentials never leave the protocol layer.

To run your own relay, see [`server/`](server/). To build against your own Kick
application instead, set `WHISPER_KICK_CLIENT_ID` and `WHISPER_KICK_CLIENT_SECRET`
at configure time.

## Build from source

Requirements:

- Windows 10/11 x64
- Qt **6.12.0** MinGW 64-bit (Qt Quick, Quick Controls 2, WebSockets, SVG, Image
  Formats)
- MinGW-w64 13.1, CMake 3.22+, and Ninja (all bundled with the Qt installer)

```powershell
cmake --preset default          # configure
cmake --build --preset default  # build
ctest --preset default          # run the C++ and QML suites
```

The shipped `CMakePresets.json` expects Qt at `C:\Qt\6.12.0\mingw_64` and the
toolchain at `C:\Qt\Tools\mingw1310_64` — the layout the Qt online installer produces.
Running `build\Whisper.exe` on its own needs Qt's DLLs beside it, so launch it from
Qt Creator or deploy it with `windeployqt`. The bundled
[`.github/scripts/install-qt-kit.py`](.github/scripts/install-qt-kit.py) installs the
exact kit CI uses if you would rather not run the Qt installer.

This published repository is a source-only drop, so it carries no test sources and
the test targets turn themselves off. The full development tree is where the suites
live.

## What it deliberately is not

- **No embedded video player.** This is a chat client; Kick's player is one click
  away in your browser.
- **No splits, no second chat pane.** v1 is tabs, and only tabs.
- **No account system of its own.** You bring your Kick credentials; there is no
  Whisper server that stores them.

Chat text is selectable and copyable, and the window resizes without clipping it.

## License

Whisper does not carry a license file yet; treat the source as all rights reserved
until one is added.

Qt is used under the LGPL v3 and redistributed as unmodified shared libraries;
miniaudio is public domain / MIT-0. Kick's badge artwork and bundled emote stills
belong to Kick and their creators and are included only to display them. The
published archives include a `THIRD-PARTY-NOTICES.txt` with the details.
