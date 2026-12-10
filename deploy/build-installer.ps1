#Requires -Version 5.1
<#
.SYNOPSIS
    Build the per-user Whisper installer from the already-gated deploy payload.

.DESCRIPTION
    Consumes Plan 14's build/release/environment.json before doing installer
    work. A BLOCKED disposition is reported verbatim and exits 2 without
    searching for, installing, or invoking ISCC. AVAILABLE authorizes only the
    exact recorded compiler path/version.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [ValidatePattern('^\d+\.\d+\.\d+$')]
    [string]$AppVersion
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$RepoRoot = Split-Path -Parent $PSScriptRoot
$BuildDir = Join-Path $RepoRoot 'build'
$DeployDir = Join-Path $BuildDir 'deploy'
$ReleaseDir = Join-Path $BuildDir 'release'
$EnvironmentPath = Join-Path $ReleaseDir 'environment.json'
$EnvironmentRelativePath = 'build/release/environment.json'
$ReceiptPath = Join-Path $ReleaseDir 'deploy-receipt.json'
$IssPath = Join-Path $PSScriptRoot 'whisper.iss'
$ArtifactPath = Join-Path $BuildDir ("Whisper-{0}-setup.exe" -f $AppVersion)
$ArtifactRelativePath = "build/Whisper-$AppVersion-setup.exe"
$RequiredFiles = @(
    'Whisper.exe',
    'platforms\qwindows.dll',
    'tls\qschannelbackend.dll',
    'imageformats\qwebp.dll',
    'imageformats\qsvg.dll'
)
$ForbiddenDllPatterns = @(
    'qopensslbackend.dll',
    'libssl-*.dll',
    'libcrypto-*.dll',
    'avcodec-*.dll',
    'avformat-*.dll',
    'avutil-*.dll',
    'avdevice-*.dll',
    'avfilter-*.dll',
    'swscale-*.dll',
    'swresample-*.dll'
)

function Fail([string]$Message, [int]$ExitCode = 1) {
    Write-Output "installer: FAILED - $Message"
    exit $ExitCode
}

function Read-RecordedEnvironment {
    if (-not (Test-Path -LiteralPath $EnvironmentPath -PathType Leaf)) {
        Fail "missing recorded release environment: $EnvironmentRelativePath"
    }
    $environment = $null
    try {
        $environment = Get-Content -LiteralPath $EnvironmentPath -Raw | ConvertFrom-Json
    } catch {
        Fail ("recorded release environment is not valid JSON: " + $_.Exception.Message)
    }
    if ([int]$environment.schemaVersion -ne 1) {
        Fail "recorded release environment has unsupported schemaVersion=$($environment.schemaVersion)"
    }
    if ($null -eq $environment.inno -or $environment.inno.status -notin @('AVAILABLE', 'BLOCKED')) {
        Fail "recorded release environment has no valid inno disposition: $($environment.inno.status)"
    }

    if ($environment.inno.status -eq 'BLOCKED') {
        foreach ($field in @('blockedReason', 'ownerAction', 'attemptedCommand')) {
            if ([string]::IsNullOrWhiteSpace([string]$environment.inno.$field)) {
                Fail "recorded BLOCKED ISCC disposition is missing '$field'"
            }
        }
        Write-Output "installer: ISCC status=$($environment.inno.status)"
        Write-Output "installer: blockedReason=$($environment.inno.blockedReason)"
        Write-Output "installer: attemptedCommand=$($environment.inno.attemptedCommand)"
        Write-Output "installer: recordedExitCode=$($environment.inno.exitCode)"
        Write-Output "installer: ownerAction=$($environment.inno.ownerAction)"
        Fail 'recorded ISCC disposition is BLOCKED; setup artifact was not produced' 2
    }

    if ([string]::IsNullOrWhiteSpace([string]$environment.inno.path) -or
        [string]::IsNullOrWhiteSpace([string]$environment.inno.version)) {
        Fail 'recorded AVAILABLE ISCC disposition lacks its exact path/version'
    }
    return $environment
}

function Get-RecordedToolVersion([string]$Path) {
    $info = (Get-Item -LiteralPath $Path).VersionInfo
    if (-not [string]::IsNullOrWhiteSpace([string]$info.FileVersion)) {
        return ([string]$info.FileVersion).Trim()
    }
    if (-not [string]::IsNullOrWhiteSpace([string]$info.ProductVersion)) {
        return ([string]$info.ProductVersion).Trim()
    }
    return $null
}

function Assert-RecordedIscc($Environment) {
    $isccPath = [string]$Environment.inno.path
    if (-not (Test-Path -LiteralPath $isccPath -PathType Leaf)) {
        Fail "recorded AVAILABLE ISCC path is missing: $isccPath"
    }
    $actualVersion = Get-RecordedToolVersion $isccPath
    if ([string]::IsNullOrWhiteSpace([string]$actualVersion) -or
        $actualVersion -cne [string]$Environment.inno.version) {
        Fail "recorded ISCC version mismatch: recorded=$($Environment.inno.version), actual=$actualVersion, path=$isccPath"
    }
    return $isccPath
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

function Assert-DeployReceipt {
    if (-not (Test-Path -LiteralPath $ReceiptPath -PathType Leaf)) {
        Fail "missing deploy receipt: $ReceiptPath"
    }
    if (-not (Test-Path -LiteralPath $DeployDir -PathType Container)) {
        Fail "missing gated payload tree: $DeployDir"
    }
    $receipt = $null
    try {
        $receipt = Get-Content -LiteralPath $ReceiptPath -Raw | ConvertFrom-Json
    } catch {
        Fail ("deploy receipt is not valid JSON: " + $_.Exception.Message)
    }

    foreach ($field in @('schemaVersion', 'sourceCommit', 'deployOk', 'smokeExitCode', 'payloadManifest')) {
        if ($null -eq $receipt.PSObject.Properties[$field]) {
            Fail "deploy receipt is missing field '$field'"
        }
    }
    if ([int]$receipt.schemaVersion -ne 1) {
        Fail "unsupported deploy receipt schemaVersion=$($receipt.schemaVersion)"
    }
    if ($receipt.deployOk -isnot [bool] -or -not $receipt.deployOk) {
        Fail 'deploy receipt does not prove deployOk=true'
    }
    if ([int]$receipt.smokeExitCode -ne 0) {
        Fail "deploy receipt smokeExitCode=$($receipt.smokeExitCode), expected 0"
    }
    if ([string]$receipt.sourceCommit -notmatch '^[0-9a-fA-F]{40,64}$') {
        Fail 'deploy receipt has an invalid sourceCommit'
    }

    $previousPreference = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        & git -C $RepoRoot cat-file -e ($receipt.sourceCommit + '^{commit}') 2>$null
        $commitExitCode = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $previousPreference
    }
    if ($commitExitCode -ne 0) {
        Fail "deploy receipt source commit does not exist: $($receipt.sourceCommit)"
    }

    foreach ($relativePath in $RequiredFiles) {
        if (-not (Test-Path -LiteralPath (Join-Path $DeployDir $relativePath) -PathType Leaf)) {
            Fail "gated payload is missing required file: $relativePath"
        }
    }
    $forbidden = @(Get-ChildItem -LiteralPath $DeployDir -Recurse -Force -File | Where-Object {
        $name = $_.Name
        foreach ($pattern in $ForbiddenDllPatterns) {
            if ($name -like $pattern) { return $true }
        }
        return $false
    })
    if ($forbidden.Count -gt 0) {
        Fail ("gated payload contains forbidden OpenSSL/FFmpeg DLLs: " + (($forbidden.Name | Sort-Object) -join ', '))
    }

    $recorded = @($receipt.payloadManifest)
    $actual = @(Get-PayloadManifest $DeployDir)
    if ($recorded.Count -eq 0 -or $recorded.Count -ne $actual.Count) {
        Fail "payload manifest count differs from deploy receipt (recorded=$($recorded.Count), actual=$($actual.Count))"
    }
    for ($index = 0; $index -lt $actual.Count; ++$index) {
        if ([string]$recorded[$index].path -cne [string]$actual[$index].path -or
            [long]$recorded[$index].size -ne [long]$actual[$index].size -or
            [string]$recorded[$index].sha256 -cne [string]$actual[$index].sha256) {
            Fail "payload changed after the deploy gate at '$($actual[$index].path)'"
        }
    }
    return $receipt
}

# Wave-0 disposition is consumed before payload or compiler work. In particular,
# the BLOCKED branch above performs no ISCC path/PATH probe and no installation.
$Environment = Read-RecordedEnvironment
$IsccPath = Assert-RecordedIscc $Environment
Write-Output "installer: recorded ISCC path=$IsccPath version=$($Environment.inno.version)"
$receipt = Assert-DeployReceipt
if (-not (Test-Path -LiteralPath $IssPath -PathType Leaf)) {
    Fail "missing Inno Setup script: $IssPath"
}
if (Test-Path -LiteralPath $ArtifactPath) {
    Remove-Item -LiteralPath $ArtifactPath -Force
}

Push-Location -LiteralPath $PSScriptRoot
try {
    $previousPreference = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        & $IsccPath $IssPath "/DAppVersion=$AppVersion" 2>&1 | ForEach-Object { Write-Output "iscc: $_" }
        $isccExitCode = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $previousPreference
    }
} finally {
    Pop-Location
}
if ($isccExitCode -ne 0) {
    Fail "ISCC exited $isccExitCode"
}
if (-not (Test-Path -LiteralPath $ArtifactPath -PathType Leaf)) {
    Fail "ISCC returned success without expected artifact: $ArtifactRelativePath"
}

$size = (Get-Item -LiteralPath $ArtifactPath).Length
if ($size -le 0) { Fail "setup artifact is empty: $ArtifactRelativePath" }
$sha256 = (Get-FileHash -LiteralPath $ArtifactPath -Algorithm SHA256).Hash.ToLowerInvariant()
Write-Output "installer: path=$ArtifactRelativePath size=$size sha256=$sha256"
Write-Output "installer: OK - per-user setup matches gated payload sourceCommit=$($receipt.sourceCommit)"
exit 0
