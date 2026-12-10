#Requires -Version 5.1
<#
.SYNOPSIS
    Build Whisper's portable ZIP and per-user installer from one gated payload.

.DESCRIPTION
    Reads CMake PROJECT_VERSION exactly once, serializes release builds with a
    named mutex, runs the existing deploy gate, and passes the same version to
    both child package scripts. Provenance is committed-source based and fails
    closed when protected inputs drift or the recorded ISCC disposition blocks
    installer production.
#>
[CmdletBinding()]
param(
    [string]$SourceCommit = '',
    [switch]$EvidenceOnly,
    [switch]$SelfTest
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$BuildReleaseSelfTest = [bool]$SelfTest

$RepoRoot = Split-Path -Parent $PSScriptRoot
$BuildDir = Join-Path $RepoRoot 'build'
$ReleaseDir = Join-Path $BuildDir 'release'
$ReleaseJsonPath = Join-Path $ReleaseDir 'release.json'
$DeployReceiptPath = Join-Path $ReleaseDir 'deploy-receipt.json'
$EnvironmentPath = Join-Path $ReleaseDir 'environment.json'
$EnvironmentRelativePath = 'build/release/environment.json'
$EvidencePath = Join-Path $ReleaseDir 'evidence.json'
$EvidenceRelativePath = 'build/release/evidence.json'
$CanonicalBuildPath = Join-Path $ReleaseDir 'canonical-build.json'
$CanonicalBuildRelativePath = 'build/release/canonical-build.json'
$CanonicalNinjaLogPath = Join-Path $ReleaseDir 'canonical-build.ninja-log.txt'
$DeployScript = Join-Path $PSScriptRoot 'deploy.ps1'
$PortableScript = Join-Path $PSScriptRoot 'build-portable.ps1'
$InstallerScript = Join-Path $PSScriptRoot 'build-installer.ps1'
$ReleaseEvidenceScript = Join-Path $RepoRoot 'tests\release-evidence.ps1'
$ProcessRunnerScript = Join-Path $RepoRoot 'tests\process-runner.ps1'
$CleanBuildScript = Join-Path $RepoRoot 'tests\release-build-clean.ps1'
. $ProcessRunnerScript
. $CleanBuildScript

$ProtectedPayloadInputs = @(
    'src',
    'qml',
    'resources',
    'extern',
    'CMakeLists.txt',
    'CMakePresets.json',
    '.gitattributes',
    'deploy/deploy.ps1'
)
$ProtectedReleaseTooling = @(
    'deploy/build-release.ps1',
    'deploy/build-portable.ps1',
    'deploy/build-installer.ps1',
    'deploy/whisper.iss',
    'tests/release-environment.ps1',
    'tests/close-stress.ps1',
    'tests/soak.ps1',
    'tests/process-runner.ps1',
    'tests/release-build-clean.ps1',
    'tests/release-evidence.ps1'
)
$ProtectedPaths = @($ProtectedPayloadInputs + $ProtectedReleaseTooling)
$AllowedLaterDeltas = @(
    '.planning/**',
    'docs/**',
    'README*',
    'VERIFICATION.md',
    'UAT.md',
    'deploy/verify-reproducibility.ps1',
    'tests/clean-vm.ps1'
)

function Invoke-Git {
    param([string[]]$Arguments)
    $previousPreference = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $output = & git @Arguments 2>&1
        $exitCode = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $previousPreference
    }
    return [pscustomobject]@{
        Output = @($output | Where-Object { $null -ne $_ } | ForEach-Object { [string]$_ })
        ExitCode = $exitCode
    }
}

function Assert-GitSuccess($Result, [string]$Context) {
    if ($Result.ExitCode -ne 0) {
        $details = $Result.Output -join ' | '
        throw "$Context failed (exit $($Result.ExitCode)): $details"
    }
}

function Invoke-PowerShellScript {
    param([string]$Path, [hashtable]$Parameters)
    $previousPreference = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $output = & $Path @Parameters 2>&1
        $exitCode = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $previousPreference
    }
    return [pscustomobject]@{
        Output = @($output | Where-Object { $null -ne $_ } | ForEach-Object { [string]$_ })
        ExitCode = [int]$exitCode
    }
}

function Invoke-NativeCommand {
    param([string]$FileName, [string[]]$Arguments, [string]$WorkingDirectory)
    $startInfo = [System.Diagnostics.ProcessStartInfo]::new()
    $startInfo.FileName = $FileName
    $startInfo.Arguments = ($Arguments | ForEach-Object { '"' + $_.Replace('"', '\"') + '"' }) -join ' '
    $startInfo.WorkingDirectory = $WorkingDirectory
    $startInfo.UseShellExecute = $false
    $startInfo.CreateNoWindow = $true
    $startInfo.RedirectStandardOutput = $true
    $startInfo.RedirectStandardError = $true
    $process = [System.Diagnostics.Process]::new()
    $process.StartInfo = $startInfo
    try {
        $null = $process.Start()
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        $null = $process.WaitForExit()
        return [pscustomobject]@{
            Output = @((@($stdout.Result) + @($stderr.Result)) | Where-Object { $null -ne $_ } | ForEach-Object { [string]$_ })
            ExitCode = [int]$process.ExitCode
        }
    } finally {
        $process.Dispose()
    }
}

function Resolve-SourceCommit([string]$Requested) {
    if ([string]::IsNullOrWhiteSpace($Requested)) {
        $result = Invoke-Git -Arguments @('-C', $RepoRoot, 'rev-parse', 'HEAD')
    } else {
        $result = Invoke-Git -Arguments @('-C', $RepoRoot, 'rev-parse', '--verify', ($Requested + '^{commit}'))
    }
    Assert-GitSuccess $result 'resolve source commit'
    return $Result.Output[0].Trim()
}

function Assert-ProtectedInputsClean([string]$Commit) {
    $head = Invoke-Git -Arguments @('-C', $RepoRoot, 'rev-parse', 'HEAD')
    Assert-GitSuccess $head 'resolve HEAD'

    $ancestor = Invoke-Git -Arguments @('-C', $RepoRoot, 'merge-base', '--is-ancestor', $Commit, $head.Output[0])
    if ($ancestor.ExitCode -ne 0) {
        throw "sourceCommit '$Commit' is not an ancestor of HEAD '$($head.Output[0])'"
    }

    $committedDiff = @('-C', $RepoRoot, 'diff', '--quiet', $Commit, 'HEAD', '--') + $ProtectedPaths
    $committedResult = Invoke-Git -Arguments $committedDiff
    if ($committedResult.ExitCode -ne 0) {
        throw "protected payload/tooling differs between sourceCommit '$Commit' and HEAD"
    }

    $workingDiff = @('-C', $RepoRoot, 'diff', '--quiet', '--') + $ProtectedPaths
    $workingResult = Invoke-Git -Arguments $workingDiff
    if ($workingResult.ExitCode -ne 0) {
        throw 'protected payload/tooling has uncommitted working-tree changes'
    }

    $statusArgs = @('-C', $RepoRoot, 'status', '--porcelain=v1', '--untracked-files=all', '--') + $ProtectedPaths
    $status = Invoke-Git -Arguments $statusArgs
    Assert-GitSuccess $status 'inspect protected input status'
    if ($status.Output.Count -gt 0) {
        throw ("protected payload/tooling has staged or untracked changes: " + ($status.Output -join ' | '))
    }
}

function Get-BlobSha256([string]$BlobObject) {
    $startInfo = [System.Diagnostics.ProcessStartInfo]::new()
    $startInfo.FileName = 'git'
    $startInfo.Arguments = 'cat-file blob ' + $BlobObject
    $startInfo.WorkingDirectory = $RepoRoot
    $startInfo.UseShellExecute = $false
    $startInfo.CreateNoWindow = $true
    $startInfo.RedirectStandardOutput = $true
    $startInfo.RedirectStandardError = $true

    $process = [System.Diagnostics.Process]::new()
    $process.StartInfo = $startInfo
    $memory = [System.IO.MemoryStream]::new()
    try {
        $null = $process.Start()
        $process.StandardOutput.BaseStream.CopyTo($memory)
        $standardError = $process.StandardError.ReadToEnd()
        $process.WaitForExit()
        if ($process.ExitCode -ne 0) {
            throw "git cat-file blob $BlobObject failed: $standardError"
        }
        $sha = [System.Security.Cryptography.SHA256]::Create()
        try {
            return [BitConverter]::ToString($sha.ComputeHash($memory.ToArray())).Replace('-', '').ToLowerInvariant()
        } finally {
            $sha.Dispose()
        }
    } finally {
        $memory.Dispose()
        $process.Dispose()
    }
}

function Get-GitSnapshot {
    param([string]$Commit, [string[]]$Roots)
    $arguments = @('-C', $RepoRoot, 'ls-tree', '-r', '--full-tree', $Commit, '--') + $Roots
    $result = Invoke-Git -Arguments $arguments
    Assert-GitSuccess $result 'enumerate committed snapshot'

    $lookup = [System.Collections.Generic.Dictionary[string, object]]::new([StringComparer]::Ordinal)
    $paths = [System.Collections.Generic.List[string]]::new()
    foreach ($line in $result.Output) {
        if ([string]::IsNullOrWhiteSpace($line)) { continue }
        $match = [regex]::Match($line, '^\d+\s+blob\s+([0-9a-fA-F]{40,64})\t(.+)$')
        if (-not $match.Success) {
            throw "unexpected git ls-tree record: $line"
        }
        $blobObject = $match.Groups[1].Value.ToLowerInvariant()
        $relativePath = $match.Groups[2].Value
        $fullPath = Join-Path $RepoRoot ($relativePath.Replace('/', '\'))
        if (-not (Test-Path -LiteralPath $fullPath -PathType Leaf)) {
            throw "committed snapshot file is missing from the working tree: $relativePath"
        }
        $sha256 = Get-BlobSha256 $blobObject
        $lookup[$relativePath] = [pscustomobject][ordered]@{
            path       = $relativePath
            blobObject = $blobObject
            sha256     = $sha256
        }
        $paths.Add($relativePath)
    }

    $sortedPaths = [string[]]$paths.ToArray()
    [Array]::Sort($sortedPaths, [StringComparer]::Ordinal)
    $snapshot = foreach ($path in $sortedPaths) { $lookup[$path] }
    return @($snapshot)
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

function Assert-ManifestsEqual($Expected, $Actual, [string]$Context) {
    $expectedItems = @($Expected)
    $actualItems = @($Actual)
    if ($expectedItems.Count -eq 0 -or $expectedItems.Count -ne $actualItems.Count) {
        throw "$Context manifest count differs (expected=$($expectedItems.Count), actual=$($actualItems.Count))"
    }
    for ($index = 0; $index -lt $expectedItems.Count; ++$index) {
        if ([string]$expectedItems[$index].path -cne [string]$actualItems[$index].path -or
            [long]$expectedItems[$index].size -ne [long]$actualItems[$index].size -or
            [string]$expectedItems[$index].sha256 -cne [string]$actualItems[$index].sha256) {
            throw "$Context changed at '$($actualItems[$index].path)'"
        }
    }
}

function Read-EnvironmentReceipt {
    if (-not (Test-Path -LiteralPath $EnvironmentPath -PathType Leaf)) {
        throw "missing recorded release environment: $EnvironmentRelativePath"
    }
    $sha256 = (Get-FileHash -LiteralPath $EnvironmentPath -Algorithm SHA256).Hash.ToLowerInvariant()
    $environment = $null
    try {
        $environment = Get-Content -LiteralPath $EnvironmentPath -Raw | ConvertFrom-Json
    } catch {
        throw ("recorded release environment is not valid JSON: " + $_.Exception.Message)
    }
    if ([int]$environment.schemaVersion -ne 1) {
        throw "recorded release environment has unsupported schemaVersion=$($environment.schemaVersion)"
    }
    if ($null -eq $environment.inno -or $environment.inno.status -notin @('AVAILABLE', 'BLOCKED')) {
        throw "recorded release environment has no valid inno disposition: $($environment.inno.status)"
    }
    if ($environment.inno.status -eq 'BLOCKED') {
        foreach ($field in @('blockedReason', 'ownerAction', 'attemptedCommand')) {
            if ([string]::IsNullOrWhiteSpace([string]$environment.inno.$field)) {
                throw "recorded BLOCKED ISCC disposition is missing '$field'"
            }
        }
    } elseif ([string]::IsNullOrWhiteSpace([string]$environment.inno.path) -or
              [string]::IsNullOrWhiteSpace([string]$environment.inno.version)) {
        throw 'recorded AVAILABLE ISCC disposition lacks its exact path/version'
    }

    return [pscustomobject]@{
        Record = $environment
        Receipt = [pscustomobject][ordered]@{
            path   = $EnvironmentRelativePath
            sha256 = $sha256
        }
    }
}

function Assert-EnvironmentUnchanged($InitialReceipt) {
    $current = (Get-FileHash -LiteralPath $EnvironmentPath -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($current -cne $InitialReceipt.sha256) {
        throw 'recorded release environment changed during the build; rerun from a stable Wave-0 record'
    }
}

function Get-BytesSha256([byte[]]$Bytes) {
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try {
        return [BitConverter]::ToString($sha.ComputeHash($Bytes)).Replace('-', '').ToLowerInvariant()
    } finally {
        $sha.Dispose()
    }
}

function Get-CleanBuildFileReceipt {
    param([string]$Path, [string]$Root)
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { throw "Required clean-build evidence file is missing: $Path" }
    $full = [System.IO.Path]::GetFullPath($Path)
    $rootFull = [System.IO.Path]::GetFullPath($Root).TrimEnd('\', '/')
    if (-not $full.StartsWith($rootFull + '\', [System.StringComparison]::OrdinalIgnoreCase)) {
        throw "Clean-build evidence path is outside its source root: $Path"
    }
    return [pscustomobject][ordered]@{
        path = $full.Substring($rootFull.Length + 1).Replace('\', '/')
        size = (Get-Item -LiteralPath $full).Length
        sha256 = (Get-FileHash -LiteralPath $full -Algorithm SHA256).Hash.ToLowerInvariant()
    }
}

function New-BoundedStageReceipt {
    param($Run, [string]$Root)
    if ($null -eq $Run) { throw 'Bounded stage result is missing' }
    return [pscustomobject][ordered]@{
        command = [string]$Run.Command
        exitCode = [int]$Run.ExitCode
        startUtc = ([DateTime]$Run.StartUtc).ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ss.fffZ')
        endUtc = ([DateTime]$Run.EndUtc).ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ss.fffZ')
        rawStdout = Get-CleanBuildFileReceipt -Path $Run.StdOutPath -Root $Root
        rawStderr = Get-CleanBuildFileReceipt -Path $Run.StdErrPath -Root $Root
    }
}

function Assert-BoundedStageSuccess {
    param($Run, [string]$Name)
    $output = [string]$Run.StdOut + "`n" + [string]$Run.StdErr
    if ($Run.TimedOut -or -not [string]::IsNullOrEmpty($Run.CleanupError) -or
        -not [string]::IsNullOrEmpty($Run.StartError) -or -not [string]::IsNullOrEmpty($Run.OutputError)) {
        throw "$Name process failed: $output"
    }
    if ([int]$Run.ExitCode -ne 0) { throw "$Name exited $($Run.ExitCode): $output" }
}

function Invoke-CanonicalConfigureBuild {
    param(
        [string]$SourceRoot,
        [string]$BuildRoot,
        [string]$ReleaseRoot,
        [string]$CmakePath,
        [long]$Epoch,
        $CleanBuild,
        [string]$SourceCommit,
        [string]$EvidenceHead,
        [string[]]$ExtraConfigureArgs = @()
    )
    if (-not (Test-Path -LiteralPath $ReleaseRoot -PathType Container)) {
        $null = New-Item -ItemType Directory -Path $ReleaseRoot -Force
    }
    $environment = @{ SOURCE_DATE_EPOCH = [string]$Epoch; QT_HASH_SEED = '0' }
    $configureStdout = Join-Path $ReleaseRoot 'canonical-configure.stdout.txt'
    $configureStderr = Join-Path $ReleaseRoot 'canonical-configure.stderr.txt'
    $buildStdout = Join-Path $ReleaseRoot 'canonical-build.stdout.txt'
    $buildStderr = Join-Path $ReleaseRoot 'canonical-build.stderr.txt'

    $configureArgs = @('--preset', 'default') + @($ExtraConfigureArgs)
    $configureRun = Invoke-BoundedProcess -FileName $CmakePath `
        -ArgumentList $configureArgs -WorkingDirectory $SourceRoot -TimeoutSeconds 600 `
        -StdOutPath $configureStdout -StdErrPath $configureStderr -Environment $environment `
        -CleanupWaitSeconds 5 -OutputDrainSeconds 5
    Assert-BoundedStageSuccess -Run $configureRun -Name 'cmake configure'
    $configure = New-BoundedStageReceipt -Run $configureRun -Root $SourceRoot

    $buildRun = Invoke-BoundedProcess -FileName $CmakePath `
        -ArgumentList @('--build', '--preset', 'default', '--verbose', '--target', 'Whisper') `
        -WorkingDirectory $SourceRoot -TimeoutSeconds 3600 -StdOutPath $buildStdout -StdErrPath $buildStderr `
        -Environment $environment -CleanupWaitSeconds 5 -OutputDrainSeconds 5
    Assert-BoundedStageSuccess -Run $buildRun -Name 'cmake build --target Whisper'
    $build = New-BoundedStageReceipt -Run $buildRun -Root $SourceRoot

    $liveLog = Join-Path $BuildRoot '.ninja_log'
    $ninjaCopy = Join-Path $ReleaseRoot 'canonical-build.ninja-log.txt'
    $receiptPath = Join-Path $ReleaseRoot 'canonical-build.json'
    if (-not (Test-Path -LiteralPath $liveLog -PathType Leaf)) { throw 'cmake build returned success without build/.ninja_log' }
    Copy-Item -LiteralPath $liveLog -Destination $ninjaCopy -Force
    if ((Get-FileHash -LiteralPath $liveLog -Algorithm SHA256).Hash.ToLowerInvariant() -cne
        (Get-FileHash -LiteralPath $ninjaCopy -Algorithm SHA256).Hash.ToLowerInvariant()) {
        throw 'Canonical Ninja log copy is not byte-identical to build/.ninja_log'
    }
    $summary = New-CleanBuildEvidenceSummary -BuildRoot $BuildRoot -SourceDateEpoch $Epoch -CleanBuild $CleanBuild
    $receipt = [pscustomobject][ordered]@{
        schemaVersion = 1
        status = 'passed'
        sourceCommit = $SourceCommit
        evidenceHead = $EvidenceHead
        deterministicEnvironment = [pscustomobject][ordered]@{
            sourceDateEpoch = [string]$Epoch
            qtHashSeed = '0'
        }
        cleanBuild = $CleanBuild
        configure = $configure
        build = $build
        ninjaLog = Get-CleanBuildFileReceipt -Path $ninjaCopy -Root $SourceRoot
        compileEvidence = $summary.compileEvidence
        rccEvidence = $summary.rccEvidence
    }
    Write-JsonAtomic -Path $receiptPath -Value $receipt
    $buildEvidence = Get-CleanBuildFileReceipt -Path $receiptPath -Root $SourceRoot
    $buildEvidence | Add-Member -Force -MemberType NoteProperty -Name fingerprint -Value $summary.fingerprint
    return [pscustomobject][ordered]@{
        Receipt = $receipt
        BuildEvidence = $buildEvidence
        Summary = $summary
    }
}

function Invoke-CanonicalBuildFixtureSelfTest {
    $realEvidencePaths = @($ReleaseJsonPath, (Join-Path $ReleaseDir 'reproducibility.json'), $CanonicalBuildPath)
    $realEvidenceBefore = @{}
    foreach ($path in $realEvidencePaths) {
        if (Test-Path -LiteralPath $path -PathType Leaf) {
            $realEvidenceBefore[$path] = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
        }
    }
    $helperValidation = Invoke-BoundedProcess -FileName 'powershell' `
        -ArgumentList @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $CleanBuildScript, '-ValidateOnly') `
        -WorkingDirectory $RepoRoot -TimeoutSeconds 120 -CleanupWaitSeconds 5 -OutputDrainSeconds 5
    Assert-BoundedStageSuccess -Run $helperValidation -Name 'release-build-clean validation-only controls'
    Write-Output 'PASS: build-release SelfTest invoked shared clean-build validation-only controls'

    $tempRoot = Join-Path ([System.IO.Path]::GetTempPath()) (
        'whisper-build-release-clean-' + [guid]::NewGuid().ToString('N'))
    $null = New-Item -ItemType Directory -Path $tempRoot
    try {
        $source = Join-Path $tempRoot 'source'
        $build = Join-Path $source 'build'
        $release = Join-Path $build 'release'
        $failed = Join-Path $release 'failed-evidence'
        foreach ($directory in @(
            (Join-Path $source 'src'),
            (Join-Path $source 'extern\miniaudio'),
            (Join-Path $source 'resources\sounds'),
            (Join-Path $source 'qml\badges'),
            (Join-Path $source 'qml\Theme'),
            $failed
        )) { $null = New-Item -ItemType Directory -Path $directory -Force }

        [System.IO.File]::WriteAllText((Join-Path $source 'src\main.cpp'), "int main() { return 0; }`n", [System.Text.UTF8Encoding]::new($false))
        [System.IO.File]::WriteAllText((Join-Path $source 'extern\miniaudio\miniaudio.c'), "int whisper_fixture_c(void) { return 0; }`n", [System.Text.UTF8Encoding]::new($false))
        [System.IO.File]::WriteAllBytes((Join-Path $source 'resources\sounds\mention.wav'), [byte[]](0x52,0x49,0x46,0x46))
        [System.IO.File]::WriteAllText((Join-Path $source 'qml\badges\broadcaster.svg'), "<svg xmlns=`"http://www.w3.org/2000/svg`" width=`"1`" height=`"1`"></svg>`n", [System.Text.UTF8Encoding]::new($false))
        [System.IO.File]::WriteAllText((Join-Path $source 'qml\Main.qml'), "import QtQuick`nItem { }`n", [System.Text.UTF8Encoding]::new($false))
        [System.IO.File]::WriteAllText((Join-Path $source 'qml\Theme\Theme.qml'), "pragma Singleton`nimport QtQuick`nQtObject { }`n", [System.Text.UTF8Encoding]::new($false))
        $cmake = @'
cmake_minimum_required(VERSION 3.22)
project(Whisper VERSION 0.5.1 LANGUAGES CXX C)
find_package(Qt6 6.12 REQUIRED COMPONENTS Core Qml Gui Quick)
qt_standard_project_setup(REQUIRES 6.5)
qt_policy(SET QTP0004 NEW)
qt_add_executable(Whisper src/main.cpp extern/miniaudio/miniaudio.c)
qt_add_qml_module(Whisper
    URI Whisper
    VERSION 1.0
    QML_FILES qml/Main.qml qml/Theme/Theme.qml
)
qt_add_resources(Whisper badge_assets
    PREFIX "/badges"
    BASE "qml/badges"
    FILES qml/badges/broadcaster.svg
)
qt_add_resources(Whisper mention_sound
    PREFIX "/sounds"
    BASE "resources/sounds"
    FILES resources/sounds/mention.wav
)
target_link_libraries(Whisper PRIVATE Qt6::Core Qt6::Qml Qt6::Gui Qt6::Quick)
if(MINGW)
    target_link_options(Whisper PRIVATE "-Wl,--no-insert-timestamp")
endif()
'@
        [System.IO.File]::WriteAllText((Join-Path $source 'CMakeLists.txt'), $cmake, [System.Text.UTF8Encoding]::new($false))
        $preset = @'
{
  "version": 6,
  "cmakeMinimumRequired": { "major": 3, "minor": 22, "patch": 0 },
  "configurePresets": [{
    "name": "default",
    "generator": "Ninja",
    "binaryDir": "${sourceDir}/build",
    "cacheVariables": {
      "CMAKE_PREFIX_PATH": "C:/Qt/6.12.0/mingw_64",
      "CMAKE_C_COMPILER": "C:/Qt/Tools/mingw1310_64/bin/gcc.exe",
      "CMAKE_CXX_COMPILER": "C:/Qt/Tools/mingw1310_64/bin/g++.exe",
      "CMAKE_MAKE_PROGRAM": "C:/Qt/Tools/Ninja/ninja.exe"
    },
    "environment": { "PATH": "C:\\Qt\\Tools\\mingw1310_64\\bin;C:\\Qt\\6.12.0\\mingw_64\\bin;$penv{PATH}" }
  }],
  "buildPresets": [{ "name": "default", "configurePreset": "default" }]
}
'@
        [System.IO.File]::WriteAllText((Join-Path $source 'CMakePresets.json'), $preset, [System.Text.UTF8Encoding]::new($false))

        $releaseSentinel = Join-Path $release 'release.json'
        $failedSentinel = Join-Path $failed 'reproducibility.json'
        [System.IO.File]::WriteAllBytes($releaseSentinel, [byte[]](1,7,1,7))
        [System.IO.File]::WriteAllBytes($failedSentinel, [byte[]](2,8,2,8))
        [System.IO.File]::WriteAllBytes((Join-Path $build 'stale.obj'), [byte[]](3,9))
        [System.IO.File]::WriteAllBytes((Join-Path $build 'qrc_stale.cpp'), [byte[]](4,10))
        $clean = Invoke-CanonicalClean -BuildRoot $build
        if ($clean.removedEntryCount -ne 2 -or (Test-Path -LiteralPath (Join-Path $build 'stale.obj')) -or
            (Test-Path -LiteralPath (Join-Path $build 'qrc_stale.cpp'))) {
            throw 'Miniature clean fixture left stale build outputs'
        }
        if ([Convert]::ToBase64String([System.IO.File]::ReadAllBytes($releaseSentinel)) -cne 'AQcBBw==' -or
            [Convert]::ToBase64String([System.IO.File]::ReadAllBytes($failedSentinel)) -cne 'AggCCA==') {
            throw 'Miniature clean fixture changed preserved evidence sentinels'
        }
        Write-Output 'PASS: miniature canonical clean removed stale outputs and preserved release/failed sentinels'

        $fixtureCommit = '1111111111111111111111111111111111111111'
        $fixtureEpoch = [long]1700000000
        $result = Invoke-CanonicalConfigureBuild -SourceRoot $source -BuildRoot $build -ReleaseRoot $release `
            -CmakePath 'C:/Qt/Tools/CMake_64/bin/cmake.exe' -Epoch $fixtureEpoch -CleanBuild $clean `
            -SourceCommit $fixtureCommit -EvidenceHead $fixtureCommit
        if ($result.Receipt.status -cne 'passed' -or @($result.Receipt.rccEvidence).Count -ne 5) {
            throw 'Miniature canonical build did not produce the required clean-build receipt'
        }
        $verify = Invoke-BoundedProcess -FileName 'powershell' `
            -ArgumentList @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $CleanBuildScript, '-VerifyReceipt',
                '-BuildRoot', $build, '-ReceiptPath', (Join-Path $release 'canonical-build.json'), '-EvidenceRoot', $source,
                '-ExpectedReceiptSha256', [string]$result.BuildEvidence.sha256,
                '-ExpectedSourceCommit', $fixtureCommit, '-ExpectedEvidenceHead', $fixtureCommit) `
            -WorkingDirectory $source -TimeoutSeconds 120 -CleanupWaitSeconds 5 -OutputDrainSeconds 5
        Assert-BoundedStageSuccess -Run $verify -Name 'miniature canonical receipt verification'
        Write-Output 'PASS: miniature CMake/Ninja/Qt build produced fresh C/C++ and all five RCC records accepted by the shared validator'

        # 261208-wb7: prove the relay/blanking -D arguments reach the configure
        # command verbatim. The fixture declares none of these cache vars, so
        # CMake only warns about unused -D entries and still exits 0; the
        # receipt shape is unchanged because the argument text already rides in
        # the existing `command` field.
        $relayFixtureArgs = @('-DWHISPER_DISABLE_LOCAL_CREDENTIALS=ON',
            '-DWHISPER_KICK_CLIENT_ID=', '-DWHISPER_KICK_CLIENT_SECRET=',
            '-DWHISPER_PROXY_URL=https://relay.example')
        $relayResult = Invoke-CanonicalConfigureBuild -SourceRoot $source -BuildRoot $build -ReleaseRoot $release `
            -CmakePath 'C:/Qt/Tools/CMake_64/bin/cmake.exe' -Epoch $fixtureEpoch -CleanBuild $clean `
            -SourceCommit $fixtureCommit -EvidenceHead $fixtureCommit `
            -ExtraConfigureArgs $relayFixtureArgs
        if ($relayResult.Receipt.status -cne 'passed') {
            throw 'Miniature relay-configure run did not produce a passed receipt'
        }
        $configureCommand = [string]$relayResult.Receipt.configure.command
        foreach ($arg in $relayFixtureArgs) {
            if (-not $configureCommand.Contains($arg)) {
                throw "build-release SelfTest: configure command omitted relay argument '$arg'"
            }
        }
        Write-Output 'PASS: relay/blanking -D arguments reach the canonical configure command'
    } finally {
        foreach ($path in $realEvidencePaths) {
            $before = if ($realEvidenceBefore.ContainsKey($path)) { [string]$realEvidenceBefore[$path] } else { '' }
            $after = if (Test-Path -LiteralPath $path -PathType Leaf) {
                (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
            } else { '' }
            if ($before -cne $after) { throw "Build-release SelfTest changed real release evidence: $path" }
        }
        Remove-Item -LiteralPath $tempRoot -Recurse -Force -ErrorAction SilentlyContinue
    }
}

function Write-JsonAtomic([string]$Path, $Value) {
    $directory = Split-Path -Parent $Path
    if (-not (Test-Path -LiteralPath $directory)) {
        $null = New-Item -ItemType Directory -Path $directory -Force
    }
    $tempPath = $Path + '.tmp-' + [guid]::NewGuid().ToString('N')
    $backupPath = $Path + '.bak-' + [guid]::NewGuid().ToString('N')
    $targetExisted = Test-Path -LiteralPath $Path -PathType Leaf
    $originalHash = if ($targetExisted) { (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant() } else { '' }
    $installed = $false
    $retainBackup = $false
    try {
        $json = $Value | ConvertTo-Json -Depth 12
        $expectedBytes = [System.Text.Encoding]::UTF8.GetBytes($json)
        [System.IO.File]::WriteAllBytes($tempPath, $expectedBytes)
        if ($targetExisted) {
            [System.IO.File]::Replace($tempPath, $Path, $backupPath)
        } else {
            Move-Item -LiteralPath $tempPath -Destination $Path -Force
        }
        $installed = $true
        $actualHash = Get-BytesSha256 -Bytes ([System.IO.File]::ReadAllBytes($Path))
        if ($actualHash -cne (Get-BytesSha256 -Bytes $expectedBytes)) {
            throw 'atomic JSON replacement did not read back byte-identical content'
        }
    } catch {
        $rollbackFailed = $false
        if ($installed) {
            try {
                if ($targetExisted -and (Test-Path -LiteralPath $backupPath -PathType Leaf)) {
                    [System.IO.File]::Copy($backupPath, $Path, $true)
                    if ((Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant() -cne $originalHash) {
                        throw 'restored receipt hash differs from the last good receipt'
                    }
                } elseif (-not $targetExisted -and (Test-Path -LiteralPath $Path)) {
                    Remove-Item -LiteralPath $Path -Force
                }
            } catch {
                $rollbackFailed = $true
                $retainBackup = $true
            }
        }
        if (Test-Path -LiteralPath $tempPath) {
            Remove-Item -LiteralPath $tempPath -Force -ErrorAction SilentlyContinue
        }
        if (Test-Path -LiteralPath $backupPath) {
            if ($rollbackFailed) {
                throw ("atomic JSON write failed and last-good rollback failed; backup retained at $backupPath`: " + $_.Exception.Message)
            }
            Remove-Item -LiteralPath $backupPath -Force -ErrorAction SilentlyContinue
        }
        throw
    } finally {
        if (Test-Path -LiteralPath $tempPath) {
            Remove-Item -LiteralPath $tempPath -Force -ErrorAction SilentlyContinue
        }
        if (-not $retainBackup -and (Test-Path -LiteralPath $backupPath)) {
            Remove-Item -LiteralPath $backupPath -Force -ErrorAction SilentlyContinue
        }
    }
}

function Invoke-WriteJsonAtomicSelfTest {
    $tempRoot = Join-Path ([System.IO.Path]::GetTempPath()) (
        'whisper-build-release-json-' + [guid]::NewGuid().ToString('N'))
    $null = New-Item -ItemType Directory -Path $tempRoot
    try {
        $fixture = [pscustomobject][ordered]@{
            schemaVersion = 1
            status = 'fixture'
            nested = [pscustomobject][ordered]@{
                message = 'exact UTF-8: café'
                values = @(1, 2, 3)
                enabled = $true
            }
        }
        $path = Join-Path $tempRoot 'nested\deeper\fixture.json'
        Write-JsonAtomic -Path $path -Value $fixture
        $expectedBytes = [System.Text.Encoding]::UTF8.GetBytes(
            ($fixture | ConvertTo-Json -Depth 12))
        $actualBytes = [System.IO.File]::ReadAllBytes($path)
        if ($actualBytes.Length -ne $expectedBytes.Length) {
            throw 'Write-JsonAtomic self-test byte length differs'
        }
        for ($index = 0; $index -lt $expectedBytes.Length; ++$index) {
            if ($actualBytes[$index] -ne $expectedBytes[$index]) {
                throw "Write-JsonAtomic self-test byte differs at index $index"
            }
        }
        $expectedHash = Get-BytesSha256 -Bytes $expectedBytes
        $actualHash = Get-BytesSha256 -Bytes $actualBytes
        if ($actualHash -cne $expectedHash) {
            throw 'Write-JsonAtomic self-test SHA-256 differs'
        }
        Write-Output "PASS: build-release Write-JsonAtomic exact-byte self-test passed ($actualHash)"
    } finally {
        if (Test-Path -LiteralPath $tempRoot -PathType Container) {
            Remove-Item -LiteralPath $tempRoot -Recurse -Force
        }
    }
}

function Get-ArtifactInfo([string]$Path, [string]$RelativePath) {
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
        throw "package script did not produce expected artifact: $RelativePath"
    }
    $size = (Get-Item -LiteralPath $Path).Length
    if ($size -le 0) { throw "package artifact is empty: $RelativePath" }
    return [pscustomobject][ordered]@{
        path   = $RelativePath
        size   = $size
        sha256 = (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
    }
}

function New-ReleaseReceipt {
    param([string]$Status, $Artifacts, $DeployReceipt, $EnvironmentReceipt,
          $PayloadInputSnapshot, $ReleaseToolingSnapshot, $AllowedDeltaPolicy,
          $CleanBuild, $DeterministicEnvironment, $BuildEvidence, $Blocker)
    $record = [ordered]@{
        schemaVersion          = 1
        status                 = $Status
        timestampUtc           = [DateTime]::UtcNow.ToString('yyyy-MM-ddTHH:mm:ssZ')
        version                = $AppVersion
        sourceCommit           = $SourceCommit
        evidenceHead           = $EvidenceHead
        cleanBuild             = $CleanBuild
        deterministicEnvironment = $DeterministicEnvironment
        buildEvidence          = $BuildEvidence
        deployOk               = $DeployReceipt.deployOk
        smokeExitCode          = $DeployReceipt.smokeExitCode
        environmentReceipt     = $EnvironmentReceipt
        payloadManifest        = $PayloadManifest
        payloadInputSnapshot   = $PayloadInputSnapshot
        releaseToolingSnapshot = $ReleaseToolingSnapshot
        allowedDeltaPolicy     = $AllowedDeltaPolicy
        artifacts              = $Artifacts
    }
    if ($null -ne $Blocker) { $record['blocker'] = $Blocker }
    return [pscustomobject]$record
}

function Get-ReceiptWithoutEvidence {
    param($Receipt)
    $value = [ordered]@{}
    foreach ($property in $Receipt.PSObject.Properties) {
        if ($property.Name -ne 'evidenceReceipt') { $value[$property.Name] = $property.Value }
    }
    return ($value | ConvertTo-Json -Depth 12 -Compress)
}

function Invoke-EvidenceOnly {
    if (-not [string]::IsNullOrWhiteSpace($SourceCommit)) {
        throw '-EvidenceOnly does not accept -SourceCommit'
    }
    if (-not (Test-Path -LiteralPath $ReleaseJsonPath -PathType Leaf)) {
        throw 'evidence-only mode requires an existing complete release.json'
    }
    if (-not (Test-Path -LiteralPath $EvidencePath -PathType Leaf)) {
        throw "evidence-only mode requires $EvidenceRelativePath"
    }

    $releaseHashBefore = (Get-FileHash -LiteralPath $ReleaseJsonPath -Algorithm SHA256).Hash.ToLowerInvariant()
    $evidenceHashBefore = (Get-FileHash -LiteralPath $EvidencePath -Algorithm SHA256).Hash.ToLowerInvariant()
    $release = Get-Content -LiteralPath $ReleaseJsonPath -Raw | ConvertFrom-Json
    if ($release.status -ne 'complete') { throw 'evidence-only mode requires a complete release receipt' }
    Assert-ProtectedInputsClean $release.sourceCommit
    $environment = Read-EnvironmentReceipt
    if ($environment.Receipt.sha256 -cne [string]$release.environmentReceipt.sha256 -or
        $environment.Receipt.path -cne [string]$release.environmentReceipt.path) {
        throw 'environment receipt differs from the final release receipt'
    }
    $artifactsBefore = @{}
    foreach ($name in @('portable', 'setup')) {
        $artifactsBefore[$name] = Get-ArtifactInfo `
            (Join-Path $RepoRoot ($release.artifacts.$name.path.Replace('/', '\'))) $release.artifacts.$name.path
    }

    $validation = Invoke-BoundedProcess -FileName 'powershell' `
        -ArgumentList @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $ReleaseEvidenceScript, '-VerifyEvidenceOnly') `
        -WorkingDirectory $RepoRoot -TimeoutSeconds 300 -CleanupWaitSeconds 5 -OutputDrainSeconds 5
    $validationOutput = $validation.StdOut + "`n" + $validation.StdErr
    if ($validation.TimedOut -or -not [string]::IsNullOrEmpty($validation.CleanupError) -or
        -not [string]::IsNullOrEmpty($validation.StartError) -or -not [string]::IsNullOrEmpty($validation.OutputError)) {
        throw "evidence validator process failed: $validationOutput"
    }
    if ($validation.ExitCode -ne 0) {
        throw "evidence content validation failed: $validationOutput"
    }

    Assert-ProtectedInputsClean $release.sourceCommit
    Assert-EnvironmentUnchanged $environment.Receipt
    if ((Get-FileHash -LiteralPath $ReleaseJsonPath -Algorithm SHA256).Hash.ToLowerInvariant() -cne $releaseHashBefore) {
        throw 'release.json changed during evidence validation'
    }
    if ((Get-FileHash -LiteralPath $EvidencePath -Algorithm SHA256).Hash.ToLowerInvariant() -cne $evidenceHashBefore) {
        throw 'evidence.json changed during evidence validation'
    }
    foreach ($name in @('portable', 'setup')) {
        $info = Get-ArtifactInfo (Join-Path $RepoRoot ($release.artifacts.$name.path.Replace('/', '\'))) $release.artifacts.$name.path
        if ($info.sha256 -cne [string]$artifactsBefore[$name].sha256 -or
            [long]$info.size -ne [long]$artifactsBefore[$name].size) {
            throw "release artifact changed during evidence validation: $name"
        }
    }

    $release = Get-Content -LiteralPath $ReleaseJsonPath -Raw | ConvertFrom-Json
    $before = Get-ReceiptWithoutEvidence -Receipt $release
    $release | Add-Member -Force -MemberType NoteProperty -Name evidenceReceipt -Value ([pscustomobject][ordered]@{
        path = $EvidenceRelativePath
        sha256 = $evidenceHashBefore
    })
    if ((Get-ReceiptWithoutEvidence -Receipt $release) -cne $before) {
        throw 'evidence-only attachment changed a protected release provenance field'
    }
    Write-JsonAtomic $ReleaseJsonPath $release
    $written = Get-Content -LiteralPath $ReleaseJsonPath -Raw | ConvertFrom-Json
    $after = Get-ReceiptWithoutEvidence -Receipt $written
    if ($before -cne $after) {
        throw 'evidence-only attachment changed a protected release provenance field'
    }
    if ($written.evidenceReceipt.path -cne $EvidenceRelativePath -or
        $written.evidenceReceipt.sha256 -cne $evidenceHashBefore) {
        throw 'evidence-only attachment did not persist the exact evidence path/hash'
    }
    Write-Output "release: evidence attached without rebuild - $EvidenceRelativePath sha256=$evidenceHashBefore"
}

if ($BuildReleaseSelfTest) {
    try {
        if ($EvidenceOnly -or -not [string]::IsNullOrWhiteSpace($SourceCommit)) {
            throw '-SelfTest cannot be combined with -EvidenceOnly or -SourceCommit'
        }
        Invoke-WriteJsonAtomicSelfTest
        Invoke-CanonicalBuildFixtureSelfTest
        exit 0
    } catch {
        Write-Output ('release: FAILED - ' + $_.Exception.Message)
        exit 1
    }
}

$mutex = $null
$mutexLocked = $false
$previousSourceDateEpoch = $env:SOURCE_DATE_EPOCH
$previousQtHashSeed = $env:QT_HASH_SEED
try {
    # 261208-wb7: read the relay address once here; it is only ever compiled in,
    # never persisted. Fail closed if it is set but not an http(s) base URL.
    $RelayUrl = ''
    if (-not [string]::IsNullOrWhiteSpace($env:WHISPER_PROXY_URL)) {
        $RelayUrl = $env:WHISPER_PROXY_URL.Trim()
        if ($RelayUrl -notmatch '^https?://[^\s/]+') {
            throw "WHISPER_PROXY_URL must be an http(s) base URL: $RelayUrl"
        }
    }
    $rootHash = [System.Security.Cryptography.SHA256]::Create()
    try {
        $rootBytes = [System.Text.Encoding]::UTF8.GetBytes($RepoRoot.ToLowerInvariant())
        $mutexSuffix = [BitConverter]::ToString($rootHash.ComputeHash($rootBytes)).Replace('-', '').Substring(0, 24)
    } finally {
        $rootHash.Dispose()
    }
    $mutexName = 'Global\WhisperReleaseBuild-' + $mutexSuffix
    $mutex = [System.Threading.Mutex]::new($false, $mutexName)
    try {
        $mutexLocked = $mutex.WaitOne(0)
    } catch [System.Threading.AbandonedMutexException] {
        $mutexLocked = $true
    }
    if (-not $mutexLocked) {
        throw "another Whisper release build holds mutex '$mutexName'"
    }

    if ($EvidenceOnly) {
        Invoke-EvidenceOnly
        exit 0
    }

    $SourceCommit = Resolve-SourceCommit $SourceCommit
    $headResult = Invoke-Git -Arguments @('-C', $RepoRoot, 'rev-parse', 'HEAD')
    Assert-GitSuccess $headResult 'resolve evidence HEAD'
    $EvidenceHead = $headResult.Output[0].Trim()
    Assert-ProtectedInputsClean $SourceCommit

    $cmakeText = [System.IO.File]::ReadAllText((Join-Path $RepoRoot 'CMakeLists.txt'))
    $versionMatches = [regex]::Matches(
        $cmakeText,
        '(?m)^\s*project\s*\(\s*Whisper\s+VERSION\s+([0-9]+\.[0-9]+\.[0-9]+)(?=\s|\))')
    if ($versionMatches.Count -ne 1) {
        throw "expected exactly one CMake PROJECT_VERSION; observed $($versionMatches.Count)"
    }
    $AppVersion = $versionMatches[0].Groups[1].Value

    $environment = Read-EnvironmentReceipt
    $EnvironmentRecord = $environment.Record
    $EnvironmentReceipt = $environment.Receipt
    $epochResult = Invoke-Git -Arguments @('-C', $RepoRoot, 'show', '-s', '--format=%ct', $SourceCommit)
    Assert-GitSuccess $epochResult 'resolve source commit epoch'
    $epoch = $epochResult.Output[0].Trim()
    if ($epoch -notmatch '^\d+$') { throw "source commit epoch is not an integer: $epoch" }
    $cmakeEntry = @($EnvironmentRecord.toolchain | Where-Object { $_.id -eq 'cmake' })
    if ($cmakeEntry.Count -ne 1 -or -not $cmakeEntry[0].present) {
        throw 'environment receipt lacks a present CMake toolchain entry'
    }
    $CmakePath = [string]$cmakeEntry[0].probePath
    if (-not (Test-Path -LiteralPath $CmakePath -PathType Leaf)) {
        throw "recorded CMake executable is missing: $CmakePath"
    }
    $env:SOURCE_DATE_EPOCH = $epoch
    $env:QT_HASH_SEED = '0'
    $PayloadInputSnapshot = @(Get-GitSnapshot -Commit $SourceCommit -Roots $ProtectedPayloadInputs)
    $ReleaseToolingSnapshot = @(Get-GitSnapshot -Commit $SourceCommit -Roots $ProtectedReleaseTooling)
    $AllowedDeltaPolicy = [pscustomobject][ordered]@{
        protectedPayloadInputs = @($ProtectedPayloadInputs)
        protectedReleaseTooling = @($ProtectedReleaseTooling)
        allowedLaterDeltas = @($AllowedLaterDeltas)
        ignoredEvidencePaths = @('build/release/**')
        note = 'Final Plan 12 release: protectedReleaseTooling includes every evidence script; later deltas are limited to the recorded documentation/verification allow-list.'
    }

    Write-Output "release: version=$AppVersion sourceCommit=$SourceCommit"
    Write-Output "release: environment=$EnvironmentRelativePath inno=$($EnvironmentRecord.inno.status)"
    Write-Output "release: deterministic epoch=$epoch QT_HASH_SEED=0"
    $SourceExe = Join-Path $BuildDir 'Whisper.exe'
    $CleanBuild = Invoke-CanonicalClean -BuildRoot $BuildDir
    $DeterministicEnvironment = [pscustomobject][ordered]@{
        sourceDateEpoch = [string]$epoch
        qtHashSeed = '0'
    }
    $relayArg = "-DWHISPER_PROXY_URL=$RelayUrl"
    $relayDisplay = if ([string]::IsNullOrEmpty($RelayUrl)) { '(none)' } else { $RelayUrl }
    Write-Output "release: relay=$relayDisplay"
    $canonicalBuild = Invoke-CanonicalConfigureBuild -SourceRoot $RepoRoot -BuildRoot $BuildDir `
        -ReleaseRoot $ReleaseDir -CmakePath $CmakePath -Epoch ([long]$epoch) -CleanBuild $CleanBuild `
        -SourceCommit $SourceCommit -EvidenceHead $EvidenceHead `
        -ExtraConfigureArgs @('-DWHISPER_DISABLE_LOCAL_CREDENTIALS=ON', '-DWHISPER_KICK_CLIENT_ID=', '-DWHISPER_KICK_CLIENT_SECRET=', $relayArg)
    $BuildEvidence = $canonicalBuild.BuildEvidence
    if (-not (Test-Path -LiteralPath $SourceExe -PathType Leaf)) {
        throw 'cmake build returned success without build/Whisper.exe'
    }
    $deployResult = Invoke-PowerShellScript -Path $DeployScript -Parameters @{ SourceCommit = $SourceCommit }
    foreach ($line in $deployResult.Output) { Write-Output $line }
    $deployExitCode = $deployResult.ExitCode
    if ($deployExitCode -ne 0) {
        throw "deploy/deploy.ps1 exited $deployExitCode; no release receipt was completed"
    }
    if (-not (Test-Path -LiteralPath $DeployReceiptPath -PathType Leaf)) {
        throw 'deploy gate returned success without deploy-receipt.json'
    }
    $DeployReceipt = Get-Content -LiteralPath $DeployReceiptPath -Raw | ConvertFrom-Json
    if ($DeployReceipt.deployOk -ne $true -or [int]$DeployReceipt.smokeExitCode -ne 0) {
        throw 'deploy receipt does not prove a successful deploy and smoke gate'
    }
    if ([string]$DeployReceipt.sourceCommit -cne $SourceCommit) {
        throw "deploy receipt sourceCommit='$($DeployReceipt.sourceCommit)' differs from '$SourceCommit'"
    }
    $PayloadManifest = @(Get-PayloadManifest (Join-Path $BuildDir 'deploy'))
    Assert-ManifestsEqual $DeployReceipt.payloadManifest $PayloadManifest 'deploy receipt payload'

    $portableResult = Invoke-PowerShellScript -Path $PortableScript -Parameters @{ AppVersion = $AppVersion }
    foreach ($line in $portableResult.Output) { Write-Output $line }
    $portableExitCode = $portableResult.ExitCode
    if ($portableExitCode -ne 0) {
        throw "deploy/build-portable.ps1 exited $portableExitCode"
    }
    $PortableRelativePath = "build/Whisper-$AppVersion-portable.zip"
    $PortableInfo = Get-ArtifactInfo (Join-Path $BuildDir "Whisper-$AppVersion-portable.zip") $PortableRelativePath

    # Inno records source-file timestamps in its compressed archive. Normalize
    # only filesystem metadata (never payload bytes) to the recorded commit epoch
    # so repeated clean exports produce the same setup executable.
    $payloadTimestamp = [DateTimeOffset]::FromUnixTimeSeconds([long]$epoch).UtcDateTime
    Get-ChildItem -LiteralPath (Join-Path $BuildDir 'deploy') -Recurse -Force -File | ForEach-Object {
        $_.LastWriteTimeUtc = $payloadTimestamp
    }
    Write-Output "release: normalized installer payload timestamps to epoch=$epoch"

    $setupResult = Invoke-PowerShellScript -Path $InstallerScript -Parameters @{ AppVersion = $AppVersion }
    foreach ($line in $setupResult.Output) { Write-Output $line }
    $setupExitCode = $setupResult.ExitCode
    if ($setupExitCode -eq 2) {
        Assert-EnvironmentUnchanged $EnvironmentReceipt
        $blocker = [pscustomobject][ordered]@{
            type             = 'iscc-blocked'
            status           = $EnvironmentRecord.inno.status
            path             = $EnvironmentRecord.inno.path
            version          = $EnvironmentRecord.inno.version
            attemptedCommand = $EnvironmentRecord.inno.attemptedCommand
            exitCode         = $EnvironmentRecord.inno.exitCode
            blockedReason    = $EnvironmentRecord.inno.blockedReason
            ownerAction      = $EnvironmentRecord.inno.ownerAction
            environmentReceipt = $EnvironmentReceipt
        }
        $artifacts = [ordered]@{
            portable = $PortableInfo
            setup    = $null
        }
        $blockedReceipt = New-ReleaseReceipt -Status 'blocked' -Artifacts $artifacts `
            -DeployReceipt $DeployReceipt -EnvironmentReceipt $EnvironmentReceipt `
            -PayloadInputSnapshot $PayloadInputSnapshot -ReleaseToolingSnapshot $ReleaseToolingSnapshot `
            -AllowedDeltaPolicy $AllowedDeltaPolicy -CleanBuild $CleanBuild `
            -DeterministicEnvironment $DeterministicEnvironment -BuildEvidence $BuildEvidence -Blocker $blocker
        Write-JsonAtomic $ReleaseJsonPath $blockedReceipt
        Write-Output "release: BLOCKED - $($EnvironmentRecord.inno.blockedReason)"
        Write-Output "release: ownerAction - $($EnvironmentRecord.inno.ownerAction)"
        Write-Output "release: portable artifact and provenance recorded; setup artifact not produced"
        exit 2
    }
    if ($setupExitCode -ne 0) {
        throw "deploy/build-installer.ps1 exited $setupExitCode"
    }

    Assert-EnvironmentUnchanged $EnvironmentReceipt
    $SetupRelativePath = "build/Whisper-$AppVersion-setup.exe"
    $SetupInfo = Get-ArtifactInfo (Join-Path $BuildDir "Whisper-$AppVersion-setup.exe") $SetupRelativePath
    $artifacts = [ordered]@{
        portable = $PortableInfo
        setup    = $SetupInfo
    }
    $releaseReceipt = New-ReleaseReceipt -Status 'complete' -Artifacts $artifacts `
        -DeployReceipt $DeployReceipt -EnvironmentReceipt $EnvironmentReceipt `
        -PayloadInputSnapshot $PayloadInputSnapshot -ReleaseToolingSnapshot $ReleaseToolingSnapshot `
        -AllowedDeltaPolicy $AllowedDeltaPolicy -CleanBuild $CleanBuild `
        -DeterministicEnvironment $DeterministicEnvironment -BuildEvidence $BuildEvidence
    Write-JsonAtomic $ReleaseJsonPath $releaseReceipt
    Write-Output "release: OK - portable and setup artifacts recorded in $ReleaseJsonPath"
    exit 0
} catch {
    Write-Output ("release: FAILED - " + $_.Exception.Message)
    exit 1
} finally {
    $env:SOURCE_DATE_EPOCH = $previousSourceDateEpoch
    $env:QT_HASH_SEED = $previousQtHashSeed
    if ($null -ne $mutex) {
        if ($mutexLocked) {
            try { $mutex.ReleaseMutex() } catch { }
        }
        $mutex.Dispose()
    }
}
