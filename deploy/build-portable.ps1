#Requires -Version 5.1
<#
.SYNOPSIS
    Package the already-gated build/deploy tree as a deterministic portable ZIP.

.DESCRIPTION
    Consumes deploy/deploy-receipt.json, re-hashes the complete payload, and
    refuses to package a missing/stale/failed receipt or a payload that no
    longer matches it. The CMake-derived version is supplied by build-release.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [ValidatePattern('^\d+\.\d+\.\d+$')]
    [string]$AppVersion
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
Add-Type -AssemblyName System.IO.Compression | Out-Null
Add-Type -AssemblyName System.IO.Compression.FileSystem | Out-Null

$RepoRoot = Split-Path -Parent $PSScriptRoot
$BuildDir = Join-Path $RepoRoot 'build'
$DeployDir = Join-Path $BuildDir 'deploy'
$ReceiptPath = Join-Path $BuildDir 'release\deploy-receipt.json'
$ArtifactPath = Join-Path $BuildDir ("Whisper-{0}-portable.zip" -f $AppVersion)
$ArtifactRelativePath = "build/Whisper-$AppVersion-portable.zip"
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

function Fail([string]$Message) {
    Write-Output "portable: FAILED - $Message"
    exit 1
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

function Get-StreamSha256([System.IO.Stream]$Stream) {
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try {
        return [BitConverter]::ToString($sha.ComputeHash($Stream)).Replace('-', '').ToLowerInvariant()
    } finally {
        $sha.Dispose()
    }
}

function Assert-ZipMatchesPayload([string]$ZipPath) {
    $payloadFiles = @(Get-PayloadManifest $DeployDir)
    $payloadItems = @(Get-ChildItem -LiteralPath $DeployDir -Recurse -Force)
    $expectedNames = @($payloadItems | ForEach-Object {
        $relative = $_.FullName.Substring($DeployDir.Length).TrimStart([char[]]"\/").Replace('\', '/')
        if ($_.PSIsContainer) { $relative += '/' }
        $relative
    })
    [Array]::Sort($expectedNames, [StringComparer]::Ordinal)

    $archive = [System.IO.Compression.ZipFile]::OpenRead($ZipPath)
    try {
        $actualNames = @($archive.Entries | ForEach-Object { $_.FullName })
        [Array]::Sort($actualNames, [StringComparer]::Ordinal)
        if ($actualNames.Count -ne $expectedNames.Count) {
            Fail "portable ZIP entry count differs from payload ($($expectedNames.Count) expected, $($actualNames.Count) actual)"
        }
        for ($index = 0; $index -lt $expectedNames.Count; ++$index) {
            if ($actualNames[$index] -cne $expectedNames[$index]) {
                Fail "portable ZIP entry order/name differs at index $index"
            }
        }

        foreach ($file in $payloadFiles) {
            $entry = $archive.GetEntry($file.path)
            if ($null -eq $entry) { Fail "portable ZIP is missing payload file '$($file.path)'" }
            $stream = $entry.Open()
            try {
                $sha256 = Get-StreamSha256 $stream
            } finally {
                $stream.Dispose()
            }
            if ($sha256 -cne $file.sha256) {
                Fail "portable ZIP content hash differs for '$($file.path)'"
            }
        }
    } finally {
        $archive.Dispose()
    }
}

$receipt = Assert-DeployReceipt
$items = @(Get-ChildItem -LiteralPath $DeployDir -Recurse -Force)
$entryNames = @($items | ForEach-Object {
    $relative = $_.FullName.Substring($DeployDir.Length).TrimStart([char[]]"\/").Replace('\', '/')
    if ($_.PSIsContainer) { $relative += '/' }
    $relative
})
[Array]::Sort($entryNames, [StringComparer]::Ordinal)

$tempPath = $ArtifactPath + '.tmp'
if (Test-Path -LiteralPath $tempPath) { Remove-Item -LiteralPath $tempPath -Force }
$fixedTime = [DateTimeOffset]::new(1980, 1, 1, 0, 0, 0, [TimeSpan]::Zero)
$fileStream = [System.IO.File]::Open(
    $tempPath,
    [System.IO.FileMode]::Create,
    [System.IO.FileAccess]::ReadWrite,
    [System.IO.FileShare]::None)
try {
    $archive = [System.IO.Compression.ZipArchive]::new(
        $fileStream,
        [System.IO.Compression.ZipArchiveMode]::Create,
        $false)
    try {
        foreach ($entryName in $entryNames) {
            $entry = $archive.CreateEntry($entryName, [System.IO.Compression.CompressionLevel]::Optimal)
            $entry.LastWriteTime = $fixedTime
            $entry.ExternalAttributes = 0
            if ($entryName.EndsWith('/')) { continue }

            $sourcePath = Join-Path $DeployDir ($entryName.Replace('/', '\'))
            $input = [System.IO.File]::OpenRead($sourcePath)
            try {
                $output = $entry.Open()
                try { $input.CopyTo($output) } finally { $output.Dispose() }
            } finally {
                $input.Dispose()
            }
        }
    } finally {
        $archive.Dispose()
    }
} finally {
    $fileStream.Dispose()
}

Move-Item -LiteralPath $tempPath -Destination $ArtifactPath -Force
Assert-ZipMatchesPayload $ArtifactPath

$size = (Get-Item -LiteralPath $ArtifactPath).Length
$sha256 = (Get-FileHash -LiteralPath $ArtifactPath -Algorithm SHA256).Hash.ToLowerInvariant()
Write-Output "portable: path=$ArtifactRelativePath size=$size sha256=$sha256"
Write-Output "portable: OK - deterministic ZIP matches gated payload sourceCommit=$($receipt.sourceCommit)"
exit 0
