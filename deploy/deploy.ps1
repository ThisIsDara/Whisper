# deploy/deploy.ps1 — the phase-exit artifact ritual (01-03 Task 3, Pitfall 7)
#
# Builds the Schannel-only deployable artifact into build\deploy\ and proves
# it with the offline smoke gate, run FROM the deployed directory. This
# script is re-run at every phase exit from now on — "works on my machine"
# is never the whole test strategy.
#
# Idempotent by rebuild-from-scratch: the deploy tree is wiped and recreated
# on every run, so the artifact is always exactly what windeployqt produces
# today — no stale-DLL drift between phases.
#
# Usage:  powershell -ExecutionPolicy Bypass -File deploy\deploy.ps1
#         powershell -ExecutionPolicy Bypass -File deploy\deploy.ps1 -KitPath C:\Qt\6.12.0\mingw_64
#         powershell -ExecutionPolicy Bypass -File deploy\deploy.ps1 -SourceCommit <commit>
# Exit:   0 = artifact built, Schannel-only plugin set verified,
#            deployed --smoke passed from its own directory, receipt written.

param(
    # The Qt kit whose windeployqt ships the artifact (the 01-01 binding kit).
    [string]$KitPath = "C:\Qt\6.12.0\mingw_64",
    # The MinGW toolchain that built the exe — the compiler runtime's home
    # when windeployqt's --compiler-runtime cannot source it from the kit bin.
    [string]$MingwBin = "C:\Qt\Tools\mingw1310_64\bin",
    # Reviewed source identity for this payload. Defaults to HEAD; an explicit
    # clean-archive commit is resolved and recorded rather than copied blindly.
    [string]$SourceCommit = ''
)

$ErrorActionPreference = "Stop"

$RepoRoot = Split-Path -Parent $PSScriptRoot
$BuildDir = Join-Path $RepoRoot "build"
$DeployDir = Join-Path $BuildDir "deploy"
$ReleaseDir = Join-Path $BuildDir "release"
$ReceiptPath = Join-Path $ReleaseDir "deploy-receipt.json"
$SourceExe = Join-Path $BuildDir "Whisper.exe"
$WinDeployQt = Join-Path $KitPath "bin\windeployqt.exe"

function Fail([string]$message) {
    Write-Output "deploy: FAILED - $message"
    exit 1
}

function Resolve-SourceCommit([string]$Requested) {
    if ([string]::IsNullOrWhiteSpace($Requested)) {
        $arguments = @('-C', $RepoRoot, 'rev-parse', 'HEAD')
    } else {
        $arguments = @('-C', $RepoRoot, 'rev-parse', '--verify', ($Requested + '^{commit}'))
    }

    $previousPreference = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $output = & git @arguments 2>&1
        $exitCode = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $previousPreference
    }
    if ($exitCode -ne 0 -or [string]::IsNullOrWhiteSpace([string]$output)) {
        Fail "could not resolve source commit '$Requested' in $RepoRoot"
    }
    return ([string]$output).Trim()
}

function Get-PayloadManifest([string]$Root) {
    $relativePaths = @(Get-ChildItem -LiteralPath $Root -Recurse -Force -File | ForEach-Object {
        $_.FullName.Substring($Root.Length).TrimStart([char[]]"\/").Replace('\', '/')
    })
    [Array]::Sort($relativePaths, [StringComparer]::Ordinal)

    $manifest = foreach ($relativePath in $relativePaths) {
        $fullPath = Join-Path $Root ($relativePath.Replace('/', '\'))
        [pscustomobject][ordered]@{
            path   = $relativePath
            size   = (Get-Item -LiteralPath $fullPath).Length
            sha256 = (Get-FileHash -LiteralPath $fullPath -Algorithm SHA256).Hash.ToLowerInvariant()
        }
    }
    return @($manifest)
}

function Write-JsonAtomic([string]$Path, $Value) {
    $directory = Split-Path -Parent $Path
    if (-not (Test-Path -LiteralPath $directory)) {
        $null = New-Item -ItemType Directory -Path $directory -Force
    }
    $tempPath = $Path + '.tmp'
    try {
        $json = $Value | ConvertTo-Json -Depth 10
        [System.IO.File]::WriteAllText($tempPath, $json, [System.Text.UTF8Encoding]::new($false))
        Move-Item -LiteralPath $tempPath -Destination $Path -Force
    } catch {
        if (Test-Path -LiteralPath $tempPath) {
            Remove-Item -LiteralPath $tempPath -Force -ErrorAction SilentlyContinue
        }
        throw
    }
}

$SourceCommit = Resolve-SourceCommit $SourceCommit

# ── 0) Preconditions ─────────────────────────────────────────────────────
if (-not (Test-Path $SourceExe)) { Fail "build\Whisper.exe not found - run the build first" }
if (-not (Test-Path $WinDeployQt)) { Fail "windeployqt.exe not found at $WinDeployQt (pass -KitPath)" }

# ── 1) Clean redeploy: wipe and recreate ────────────────────────────────
if (Test-Path $DeployDir) {
    Remove-Item -LiteralPath $DeployDir -Recurse -Force
}
New-Item -ItemType Directory -Path $DeployDir | Out-Null
Copy-Item -LiteralPath $SourceExe -Destination $DeployDir

# ── 2) windeployqt against the DEPLOYED copy, QML imports from qml\ ──────
Write-Output "deploy: running windeployqt (qmldir = repo qml\) into build\deploy\"
$previousPreference = $ErrorActionPreference
$ErrorActionPreference = 'Continue'
try {
    $windeployOutput = & $WinDeployQt `
        --no-translations `
        --compiler-runtime `
        --qmldir (Join-Path $RepoRoot "qml") `
        (Join-Path $DeployDir "Whisper.exe") 2>&1
    $windeployExitCode = $LASTEXITCODE
} finally {
    $ErrorActionPreference = $previousPreference
}
foreach ($line in @($windeployOutput | Where-Object { $null -ne $_ })) {
    Write-Output "windeployqt: $line"
}
if ($windeployExitCode -ne 0) { Fail "windeployqt exited $windeployExitCode" }

# ── 3) MinGW compiler runtime fallback ──────────────────────────────────
# --compiler-runtime sources the DLLs from the kit bin; the online-installer
# MinGW kits keep them in the toolchain dir instead. The deployed exe cannot
# start without all three.
$runtimeDlls = @("libgcc_s_seh-1.dll", "libstdc++-6.dll", "libwinpthread-1.dll")
foreach ($dll in $runtimeDlls) {
    if (-not (Test-Path (Join-Path $DeployDir $dll))) {
        if (Test-Path (Join-Path $MingwBin $dll)) {
            Copy-Item -LiteralPath (Join-Path $MingwBin $dll) -Destination $DeployDir
            Write-Output "deploy: compiler-runtime fallback copied $dll"
        } else {
            Fail "MinGW runtime $dll missing from both the deploy tree and $MingwBin"
        }
    }
}

# ── 4) The Schannel-only rule ────────────────────────────────────────────
# Qt's sanctioned Windows deployment: ship the OS-native TLS backend and
# none of the OpenSSL ones — zero crypto DLLs to distribute, OS-managed
# trust store (STACK.md Windows Packaging & Deployment).
$opensslBackend = Join-Path $DeployDir "tls\qopensslbackend.dll"
if (Test-Path $opensslBackend) {
    Remove-Item -LiteralPath $opensslBackend -Force
    Write-Output "deploy: deleted tls\qopensslbackend.dll (Schannel-only rule)"
}
Get-ChildItem -LiteralPath $DeployDir -Filter "*.dll" | Where-Object {
    $_.Name -like "libssl-*" -or $_.Name -like "libcrypto-*"
} | ForEach-Object {
    Remove-Item -LiteralPath $_.FullName -Force
    Write-Output "deploy: deleted $($_.Name) (Schannel-only rule)"
}

# ── 5) Presence checks ───────────────────────────────────────────────────
$checks = @(
    @{ Path = "Whisper.exe";              Label = "the application" },
    @{ Path = "platforms\qwindows.dll";  Label = "windows platform plugin" },
    @{ Path = "tls\qschannelbackend.dll"; Label = "Schannel TLS backend" },
    @{ Path = "imageformats\qwebp.dll";  Label = "WebP image decoder (7TV emotes)" },
    @{ Path = "imageformats\qsvg.dll";   Label = "SVG image decoder (Kick badges)" }
)
foreach ($check in $checks) {
    if (-not (Test-Path (Join-Path $DeployDir $check.Path))) {
        Fail "missing $($check.Label): $($check.Path)"
    }
    Write-Output "deploy: present - $($check.Path) ($($check.Label))"
}
# The Whisper QML module itself is embedded in the exe via qt_add_qml_module
# resources (qmlcachegen) — there are no external Whisper QML files to copy
# or check; the deployed --smoke below is the proof it loads.

# ── 6) The offline gate FROM the deployed directory ───────────────────────
Write-Output "deploy: running the offline smoke gate from the deployed directory"
$proc = Start-Process -FilePath (Join-Path $DeployDir "Whisper.exe") `
    -ArgumentList "--smoke" -WorkingDirectory $DeployDir -PassThru
if (-not $proc.WaitForExit(30000)) {
    $proc.Kill()
    Fail "deployed --smoke still alive after 30s"
}
$smokeExitCode = [int]$proc.ExitCode
if ($smokeExitCode -ne 0) {
    Fail "deployed --smoke exited $smokeExitCode"
}
Write-Output "deploy: deployed --smoke passed (exit 0)"

# ── 7) Provenance receipt, outside the payload tree ───────────────────────
# Child package scripts consume this receipt and re-hash build\deploy before
# producing anything. A receipt is never written for a failed deploy/smoke.
$payloadManifest = Get-PayloadManifest $DeployDir
$receipt = [pscustomobject][ordered]@{
    schemaVersion  = 1
    timestampUtc   = [DateTime]::UtcNow.ToString('yyyy-MM-ddTHH:mm:ssZ')
    sourceCommit   = $SourceCommit
    deployOk       = $true
    smokeExitCode  = $smokeExitCode
    payloadManifest = $payloadManifest
}
try {
    Write-JsonAtomic $ReceiptPath $receipt
} catch {
    Fail ("could not write deploy receipt at ${ReceiptPath}: " + $_.Exception.Message)
}

Write-Output "deploy: receipt - $ReceiptPath (sourceCommit=$SourceCommit, files=$($payloadManifest.Count))"
Write-Output "deploy: OK - Schannel-only artifact in build\deploy (qschannelbackend present, no OpenSSL DLLs)"
exit 0
