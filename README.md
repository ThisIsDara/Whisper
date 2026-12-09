# Whisper

A native desktop chat client for [kick.com](https://kick.com) — live chat, Kick's own
emotes and 7TV emotes, rendered the way they look on the web. C++ with Qt 6 and QML,
no embedded browser, no Electron.

> **Status:** early. Tabs, reading, sending, emotes and moderation work; there is no
> embedded video player (and there won't be one in v1).

## What it does

- **Live chat for any channel**, with Kick's native emotes and 7TV's channel and
  global sets, animated WebP included. Kick's built-in Global and Emojis emotes
  ship with the app, so the emote picker is ready on first launch.
- **Tabs**, so several channels stay open side by side, with unread badges and
  optional restore on launch.
- **Sending**, with `:` autocomplete that resolves emote names — channel aliases
  included — through the same picker you browse with.
- **Moderation** — delete a message, time out, ban, or unban — when you sign in with
  an account that has the permissions.
- **Role badges**, coloured names, replies, pinned messages, and mention alerts you
  can point at your own sound file and volume.
- **A settings window** for chat font size, timestamps, emote scale, the default
  moderation timeout, and mention alerts.

### Download

Every tagged release attaches two Windows x64 packages, both built from the same
payload. Download the latest from the
[releases page](https://github.com/ThisIsDara/Whisper/releases/latest):

- `Whisper-<version>-win64.zip` — portable: unzip it anywhere and run `Whisper.exe`.
- `Whisper-<version>-setup.exe` — per-user installer: installs under
  `%LOCALAPPDATA%\Programs\Whisper`, adds a Start Menu shortcut, and needs no
  administrator rights.

**Released binaries sign in through a self-hosted relay.** They are built with no
Kick OAuth credentials; sign-in is completed by an optional relay configured at
build time. Watching chat, emotes included, works anonymously. To make sign-in work,
either point a build at a relay (option C below) or build with your own direct Kick
application — that is what the rest of this file is about.

---

## Build it yourself with your own Kick app

You need your own Kick OAuth client id and secret only if you want to **sign in**.
Watching chat needs nothing.

### 1. Create a Kick application

1. Open the [Kick developer settings](https://kick.com/settings/developer) and
   create an app.
2. Register this redirect URI **exactly**:

   ```
   http://127.0.0.1:8931/
   ```

   Whisper runs a tiny loopback listener on port `8931` to catch the OAuth code, so
   that port has to be free when you sign in. The URI must match character for
   character — a missing trailing slash, `localhost` instead of `127.0.0.1`, or a
   different port will all fail.
3. Copy the **client id** and **client secret**. Whisper uses authorization-code
   PKCE, but Kick's token exchange also requires the client secret, which is why
   both values are compiled in.

Whisper requests these scopes:

```
user:read channel:read chat:write moderation:ban moderation:chat_message:manage
```

### 2. Install the toolchain

| Need | Version | Notes |
|------|---------|-------|
| Windows | 10 (1809+) or 11, x64 | |
| Qt | **6.12.0**, `win64_mingw` | With **Qt WebSockets** and **Qt Image Formats** (WebP). SVG ships with the base 6.12 package; include it if your installer lists it separately. |
| MinGW-w64 | 13.1.0 | Ships with Qt under *Tools → MinGW 13.1.0* |
| CMake | 3.22 or newer | Qt Creator bundles one |
| Ninja | any recent | Ships with Qt under *Tools → Ninja* |

The easy path is the [Qt online installer](https://www.qt.io/download-qt-installer)
(Qt Creator is included). The shipped `CMakePresets.json` expects the kit at
`C:\Qt\6.12.0\mingw_64` and the toolchain at `C:\Qt\Tools\mingw1310_64` — the layout
the installer produces by default. If yours lives somewhere else, edit the four
paths in the `default` preset.

If you would rather not use the Qt installer, this repository carries the exact
script CI uses:

```powershell
# Needs Python 3 and 7-Zip on PATH. Installs the same layout into C:\Qt.
python .github\scripts\install-qt-kit.py --root C:\Qt
```

It downloads Qt 6.12.0, Qt WebSockets, Qt Image Formats, MinGW 13.1.0 and Ninja from
Qt's public repository and verifies every archive's published SHA-1. (It exists
because `aqtinstall` cannot resolve Qt 6.12's Windows repository layout yet.)

### 3. Point the build at your Kick app

Pick **one** of these. The values are baked into the executable at configure time, so
you must reconfigure after changing them.

**A. A local credentials file** (recommended — it is gitignored):

```powershell
New-Item -ItemType Directory -Force cmake | Out-Null
@'
set(WHISPER_KICK_CLIENT_ID     "your-client-id")
set(WHISPER_KICK_CLIENT_SECRET "your-client-secret")
'@ | Set-Content cmake\local-credentials.cmake
```

**B. Environment variables** for the configure run:

```powershell
$env:WHISPER_KICK_CLIENT_ID     = "your-client-id"
$env:WHISPER_KICK_CLIENT_SECRET = "your-client-secret"
```

**C. A self-hosted relay** (proxy mode — needs no local Kick credentials):

```powershell
$env:WHISPER_PROXY_URL = "https://relay.example.com"
```

In proxy mode the client sends no `client_id` or `client_secret`; the relay holds
them and performs only authorize, token exchange and refresh. Configure with
proxy mode like this (the credential include is compiled out so no direct secret can
leak into the binary):

```powershell
cmake --preset default -DWHISPER_PROXY_URL=https://relay.example.com -DWHISPER_DISABLE_LOCAL_CREDENTIALS=ON
```

See [Self-hosting the sign-in relay](#self-hosting-the-sign-in-relay).

Configure once from a fresh build directory if you previously built without them:

```powershell
Remove-Item build -Recurse -Force -ErrorAction SilentlyContinue
```

### 4. Configure and build

If `cmake` is not on PATH, the Qt installer also ships one at
`C:\Qt\Tools\CMake_64\bin\cmake.exe` — use that path in the two commands below.

```powershell
cmake --preset default
cmake --build --preset default
```

That produces `build\Whisper.exe`.

Running it straight from `build\` will usually fail to start, because Qt's DLLs are
not next to it yet. Either launch it through Qt Creator (which sets the right
environment), or deploy it:

```powershell
New-Item -ItemType Directory -Force build\deploy | Out-Null
Copy-Item build\Whisper.exe build\deploy\
& "C:\Qt\6.12.0\mingw_64\bin\windeployqt.exe" `
    --no-translations --compiler-runtime --qmldir qml build\deploy\Whisper.exe

# Ship Windows' own TLS stack instead of OpenSSL.
Remove-Item build\deploy\tls\qopensslbackend.dll -ErrorAction SilentlyContinue
.\build\deploy\Whisper.exe
```

`windeployqt` may exit non-zero after warning that it cannot find `dxcompiler.dll`
and `dxil.dll`; the MinGW kit does not ship them and Whisper does not use Direct3D
12, so the deployed folder is still complete.

### 5. Sign in

Start the app, open a channel, then use the sign-in button in the top bar. Your
browser opens Kick's consent page; approving it returns you to the app and the
token is stored with Windows DPAPI.

If the button says *"Kick sign-in is not configured"*, the build did not see your
credentials — check step 3 and reconfigure.

> **Keep your secret to yourself.** A native client cannot hide an OAuth secret;
> anyone can read it out of a binary you hand them. Build for yourself, and do not
> redistribute an executable built with your Kick application's credentials.

---

## Self-hosting the sign-in relay

The release binaries carry no Kick credentials; they sign in through a relay you
host. The relay is a small Node service in [`server/`](server/) that holds your Kick
app's client id and secret and performs **only** authorize, token exchange and
refresh — it never proxies chat. Once signed in, chat stays direct between the
client and Kick. It ships with Docker + Caddy, or runs as a plain Node process
behind an existing nginx on its own subdomain. Deployment (DNS, the three-endpoint
contract and the "no tokens stored, only the five registry columns" guarantee) is
documented in [`server/README.md`](server/README.md).

Point a build at your relay with option C above, or explicitly:

```powershell
cmake --preset default -DWHISPER_PROXY_URL=https://relay.example.com -DWHISPER_DISABLE_LOCAL_CREDENTIALS=ON
```

---

## Building from source, without credentials

Omit step 3 entirely. The build is identical, reading chat works, and the sign-in
button reports that Kick sign-in is not configured until you add credentials or a
relay URL. That is how an untagged build without a relay variable behaves; a tagged
release sets `WHISPER_PROXY_URL` from a repository variable (see
[`.github/workflows/windows.yml`](.github/workflows/windows.yml)).

## Tests

This published repository is a source-only drop: it carries no test sources, so the
test targets turn themselves off. The full development tree runs the C++ and QML
suites with:

```powershell
ctest --preset default
```

## Layout

```
src/        C++: protocol layer (kick/), models, image pipeline, settings
qml/        the entire interface, including the theme and badge artwork
server/     self-hosted sign-in relay (Node.js, no build step)
resources/  the mention sound
extern/     vendored miniaudio
.github/    the Windows build and the Qt kit installer
```

The Kick endpoints are unofficial and reverse-engineered, so all protocol code is
isolated under `src/kick/` — when Kick changes something, that is the only place to
fix.

## Licences

Whisper does not carry a licence file yet; treat the source as all rights reserved
until one is added. Kick's chat badge artwork under `qml/badges/` belongs to Kick and
is bundled only to display Kick's own badges. The bundled Kick Global and Emojis
emote stills under `resources/kick-emotes/` are Kick's built-in emotes and remain the
property of Kick and their creators; they are included only so the picker can display
them. Qt is used under the LGPL v3, and
miniaudio is public domain / MIT-0 — the published archives include a
`THIRD-PARTY-NOTICES.txt` with the details.
