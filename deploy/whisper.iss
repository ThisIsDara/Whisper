; Whisper per-user installer. AppVersion comes only from ISCC's /DAppVersion=...
; define (deploy/build-release.ps1 and deploy/build-installer.ps1 locally, the
; release workflow in CI); no release-version literal belongs here.

[Setup]
AppId={{e3bb13d3-28bc-41ad-ae95-299e63ae355d}}
AppName=Whisper
AppVerName=Whisper {#AppVersion}
AppVersion={#AppVersion}
VersionInfoVersion={#AppVersion}
VersionInfoProductName=Whisper
AppPublisher=Whisper
UninstallDisplayName=Whisper
UninstallDisplayIcon={app}\Whisper.exe
SetupIconFile=..\resources\win\installer.ico
DefaultDirName={localappdata}\Programs\Whisper
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
DisableProgramGroupPage=yes
; The in-app updater quits so its own executable is unlocked, and this launch
; entry brings it back. Restart Manager must never relaunch it as well: one
; [Run] entry is the only start, so an update never leaves two instances.
RestartApplications=no
OutputDir=..\build
OutputBaseFilename=Whisper-{#AppVersion}-setup
Compression=lzma2
SolidCompression=yes
WizardStyle=modern

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Files]
; The sole product payload: the exact tree proven by deploy/deploy.ps1.
Source: "..\build\deploy\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{autoprograms}\Whisper"; Filename: "{app}\Whisper.exe"
Name: "{autoprograms}\Uninstall Whisper"; Filename: "{uninstallexe}"

[Run]
; Runs in silent installs too, so the build the updater just closed comes back
; on its own once its files are in place.
Filename: "{app}\Whisper.exe"; Flags: nowait

; Deliberately no installer-owned application settings or user-data deletion.
; HKCU\Software\Whisper settings and user data must survive uninstall.
