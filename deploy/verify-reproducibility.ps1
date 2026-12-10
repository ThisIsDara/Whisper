#Requires -Version 5.1
<#
.SYNOPSIS
    Prove Whisper's recorded release source rebuilds the same payload and artifacts.

.DESCRIPTION
    Full mode validates release provenance, exports the exact recorded commit to
    a temporary clean source tree, supplies external Git metadata for scripts
    that require HEAD, copies only the recorded environment receipt and the
    gitignored local credential include, then configures/builds/deploys/packages.
    No credential value is read into evidence or printed by this script.

    -VerifyOnly performs the provenance, policy, snapshot, environment and
    existing-receipt checks without rebuilding or modifying the source tree.

    -ValidateOnly exercises exact UTC parsing, tree-safe stage failure cleanup,
    and the expected pre-05-38 stale-provenance refusal. It never rebuilds and
    never writes the baseline receipts.
#>
[CmdletBinding()]
param(
    [switch]$VerifyOnly,
    [switch]$ValidateOnly,
    [string]$ReleaseJsonPath = '',
    [string]$OutputPath = '',
    [string]$TempRoot = ''
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
[System.Threading.Thread]::CurrentThread.CurrentCulture =
    [System.Globalization.CultureInfo]::InvariantCulture

$RepoRoot = Split-Path -Parent $PSScriptRoot
if ([string]::IsNullOrWhiteSpace($ReleaseJsonPath)) {
    $ReleaseJsonPath = Join-Path $RepoRoot 'build\release\release.json'
} elseif (-not [System.IO.Path]::IsPathRooted($ReleaseJsonPath)) {
    $ReleaseJsonPath = Join-Path $RepoRoot $ReleaseJsonPath
}
$ReleaseJsonPath = [System.IO.Path]::GetFullPath($ReleaseJsonPath)

if ([string]::IsNullOrWhiteSpace($OutputPath)) {
    $OutputPath = Join-Path $RepoRoot 'build\release\reproducibility.json'
} elseif (-not [System.IO.Path]::IsPathRooted($OutputPath)) {
    $OutputPath = Join-Path $RepoRoot $OutputPath
}
$OutputPath = [System.IO.Path]::GetFullPath($OutputPath)

$ProcessRunnerPath = Join-Path $RepoRoot 'tests\process-runner.ps1'
$CleanBuildScript = Join-Path $RepoRoot 'tests\release-build-clean.ps1'
if (-not (Test-Path -LiteralPath $ProcessRunnerPath -PathType Leaf)) {
    throw "Shared process runner is missing: $ProcessRunnerPath"
}
if (-not (Test-Path -LiteralPath $CleanBuildScript -PathType Leaf)) {
    throw "Shared clean-build validator is missing: $CleanBuildScript"
}
$ReproducibilityValidateOnly = [bool]$ValidateOnly
$ReproducibilityVerifyOnly = [bool]$VerifyOnly
. $ProcessRunnerPath
. $CleanBuildScript
$ValidateOnly = $ReproducibilityValidateOnly
$VerifyOnly = $ReproducibilityVerifyOnly
$script:NativeStageCleanupFailed = $false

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
$AllowedLaterDeltas = @(
    '.planning/**',
    'docs/**',
    'README*',
    'VERIFICATION.md',
    'UAT.md',
    'deploy/verify-reproducibility.ps1',
    'tests/clean-vm.ps1'
)
$ProtectedPaths = @($ProtectedPayloadInputs + $ProtectedReleaseTooling)

function Invoke-Git {
    param([string[]]$Arguments)
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $output = & git @Arguments 2>&1
        $exitCode = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $previous
    }
    return [pscustomobject]@{
        Output = @($output | Where-Object { $null -ne $_ } | ForEach-Object { [string]$_ })
        ExitCode = $exitCode
    }
}

function Assert-Git {
    param($Result, [string]$Context)
    if ($Result.ExitCode -ne 0) {
        throw "$Context failed (exit $($Result.ExitCode)): $($Result.Output -join ' | ')"
    }
}

function Resolve-Commit {
    param([string]$Requested, [string]$Label)
    if ([string]$Requested -notmatch '^[0-9a-fA-F]{40,64}$') {
        throw "$Label commit is missing or malformed"
    }
    $result = Invoke-Git -Arguments @('-C', $RepoRoot, 'rev-parse', '--verify', ($Requested + '^{commit}'))
    Assert-Git $result "resolve $Label commit"
    return $result.Output[0].Trim()
}

function Get-Head {
    $result = Invoke-Git -Arguments @('-C', $RepoRoot, 'rev-parse', 'HEAD')
    Assert-Git $result 'resolve HEAD'
    return $result.Output[0].Trim()
}

function Resolve-RepoPath {
    param([string]$RelativePath)
    if ([string]::IsNullOrWhiteSpace($RelativePath) -or
        [System.IO.Path]::IsPathRooted($RelativePath) -or
        $RelativePath -match '(^|[\\/])\.\.([\\/]|$)') {
        throw "Receipt path must be repo-relative without parent traversal: $RelativePath"
    }
    return [System.IO.Path]::GetFullPath((Join-Path $RepoRoot ($RelativePath.Replace('/', '\'))))
}

function Resolve-TreePath {
    param([string]$TreeRoot, [string]$RelativePath)
    if ([string]::IsNullOrWhiteSpace($RelativePath) -or
        [System.IO.Path]::IsPathRooted($RelativePath) -or
        $RelativePath -match '(^|[\\/])\.\.([\\/]|$)') {
        throw "Tree path must be relative without parent traversal: $RelativePath"
    }
    return [System.IO.Path]::GetFullPath((Join-Path $TreeRoot ($RelativePath.Replace('/', '\'))))
}

function Assert-StringArray {
    param($Actual, [string[]]$Expected, [string]$Label)
    $items = @($Actual)
    if ($items.Count -ne $Expected.Count) { throw "$Label count differs" }
    for ($index = 0; $index -lt $Expected.Count; ++$index) {
        if ([string]$items[$index] -cne [string]$Expected[$index]) {
            throw "$Label differs at index $index"
        }
    }
}

function Assert-ReleasePolicy($Release) {
    if ($null -eq $Release.allowedDeltaPolicy) { throw 'release.json lacks allowedDeltaPolicy' }
    Assert-StringArray -Actual $Release.allowedDeltaPolicy.protectedPayloadInputs `
        -Expected $ProtectedPayloadInputs -Label 'protected payload policy'
    Assert-StringArray -Actual $Release.allowedDeltaPolicy.protectedReleaseTooling `
        -Expected $ProtectedReleaseTooling -Label 'protected tooling policy'
    Assert-StringArray -Actual $Release.allowedDeltaPolicy.allowedLaterDeltas `
        -Expected $AllowedLaterDeltas -Label 'allowed-later-delta policy'
}

function Test-PathUnderRoot {
    param([string]$Path, [string]$Root)
    if ($Path.Equals($Root, [System.StringComparison]::Ordinal)) { return $true }
    return $Path.StartsWith($Root + '/', [System.StringComparison]::Ordinal)
}

function Test-AllowedPath {
    param([string]$Path)
    foreach ($pattern in $AllowedLaterDeltas) {
        if ($pattern.EndsWith('/**', [System.StringComparison]::Ordinal)) {
            $prefix = $pattern.Substring(0, $pattern.Length - 3)
            if ($Path.StartsWith($prefix + '/', [System.StringComparison]::Ordinal)) { return $true }
        } elseif ($pattern.EndsWith('*', [System.StringComparison]::Ordinal)) {
            $prefix = $pattern.Substring(0, $pattern.Length - 1)
            if ($Path.StartsWith($prefix, [System.StringComparison]::Ordinal)) { return $true }
        } elseif ($Path.Equals($pattern, [System.StringComparison]::Ordinal)) {
            return $true
        }
    }
    return $false
}

function Get-DeltaRecords {
    param([string]$FromCommit, [string]$ToCommit)
    $startInfo = [System.Diagnostics.ProcessStartInfo]::new()
    $startInfo.FileName = 'git'
    $startInfo.Arguments = '-C "' + $RepoRoot + '" diff --name-status -z --find-renames ' +
        $FromCommit + ' ' + $ToCommit + ' --'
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
        $null = $process.WaitForExit()
        if ($process.ExitCode -ne 0) { throw "git diff failed: $standardError" }
        $text = [System.Text.Encoding]::UTF8.GetString($memory.ToArray())
    } finally {
        $memory.Dispose()
        $process.Dispose()
    }

    $parts = $text.Split([char]0)
    $records = New-Object System.Collections.ArrayList
    $index = 0
    while ($index -lt $parts.Count) {
        $status = $parts[$index]
        ++$index
        if ([string]::IsNullOrEmpty($status)) { continue }
        if ($status -notmatch '^[RCMTUXBA][0-9]*$') {
            throw "Unexpected git diff status: $status"
        }
        if ($index -ge $parts.Count) { throw "git diff status lacks a path: $status" }
        $oldPath = $parts[$index]
        ++$index
        $newPath = $oldPath
        if ($status -match '^[RC]') {
            if ($index -ge $parts.Count) { throw "git diff $status record lacks its destination path" }
            $newPath = $parts[$index]
            ++$index
        }
        $null = $records.Add([pscustomobject][ordered]@{
            status = $status
            oldPath = $oldPath
            newPath = $newPath
        })
    }
    return @($records.ToArray())
}

function Get-DeltaPaths {
    param($Records)
    $lookup = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::Ordinal)
    foreach ($record in $Records) {
        $null = $lookup.Add([string]$record.oldPath)
        $null = $lookup.Add([string]$record.newPath)
    }
    return @($lookup | Sort-Object -CaseSensitive)
}

function Get-GitBlobSha256Batch {
    param([object[]]$Entries)
    $startInfo = [System.Diagnostics.ProcessStartInfo]::new()
    $startInfo.FileName = 'git'
    $startInfo.Arguments = '-C "' + $RepoRoot + '" cat-file --batch'
    $startInfo.WorkingDirectory = $RepoRoot
    $startInfo.UseShellExecute = $false
    $startInfo.CreateNoWindow = $true
    $startInfo.RedirectStandardInput = $true
    $startInfo.RedirectStandardOutput = $true
    $startInfo.RedirectStandardError = $true

    $process = [System.Diagnostics.Process]::new()
    $process.StartInfo = $startInfo
    $hashes = @{}
    try {
        $null = $process.Start()
        foreach ($entry in $Entries) {
            $process.StandardInput.WriteLine($entry.blobObject)
            $process.StandardInput.Flush()
            $headerBytes = [System.Collections.Generic.List[byte]]::new()
            while ($true) {
                $value = $process.StandardOutput.BaseStream.ReadByte()
                if ($value -lt 0) { throw "git cat-file batch ended at $($entry.path)" }
                if ($value -eq 10) { break }
                $headerBytes.Add([byte]$value)
            }
            $header = [System.Text.Encoding]::ASCII.GetString($headerBytes.ToArray())
            $parts = $header -split ' '
            if ($parts.Count -ne 3 -or $parts[1] -ne 'blob') {
                throw "Unexpected cat-file header for $($entry.path): $header"
            }
            $size = [long]$parts[2]
            $buffer = New-Object byte[] $size
            $offset = 0
            while ($offset -lt $size) {
                $read = $process.StandardOutput.BaseStream.Read($buffer, $offset, [int]($size - $offset))
                if ($read -le 0) { throw "Short cat-file blob for $($entry.path)" }
                $offset += $read
            }
            if ($process.StandardOutput.BaseStream.ReadByte() -ne 10) {
                throw "Missing cat-file delimiter for $($entry.path)"
            }
            $sha = [System.Security.Cryptography.SHA256]::Create()
            try {
                $hashes[$entry.path] = [BitConverter]::ToString($sha.ComputeHash($buffer)).Replace('-', '').ToLowerInvariant()
            } finally {
                $sha.Dispose()
            }
        }
        $process.StandardInput.Close()
        $null = $process.WaitForExit(30000)
        if (-not $process.HasExited -or $process.ExitCode -ne 0) {
            throw 'git cat-file batch failed: ' + $process.StandardError.ReadToEnd()
        }
        return $hashes
    } finally {
        $process.Dispose()
    }
}

function Get-GitSnapshot {
    param([string]$Commit, [string[]]$Roots)
    $result = Invoke-Git -Arguments (@('-C', $RepoRoot, 'ls-tree', '-r', '--full-tree', $Commit, '--') + $Roots)
    Assert-Git $result 'enumerate committed snapshot'
    $entries = @()
    foreach ($line in $result.Output) {
        if ([string]::IsNullOrWhiteSpace($line)) { continue }
        $match = [regex]::Match($line, '^\d+\s+blob\s+([0-9a-fA-F]{40,64})\t(.+)$')
        if (-not $match.Success) { throw "Unexpected git ls-tree record: $line" }
        $entries += [pscustomobject]@{
            path = $match.Groups[2].Value
            blobObject = $match.Groups[1].Value.ToLowerInvariant()
        }
    }
    if ($entries.Count -eq 0) { throw 'Committed snapshot is empty' }
    $hashes = Get-GitBlobSha256Batch -Entries $entries
    $lookup = @{}
    foreach ($entry in $entries) { $lookup[$entry.path] = $entry }
    $paths = @($entries | ForEach-Object { $_.path })
    [Array]::Sort($paths, [System.StringComparer]::Ordinal)
    return @($paths | ForEach-Object {
        $entry = $lookup[$_]
        [pscustomobject][ordered]@{
            path = $entry.path
            blobObject = $entry.blobObject
            sha256 = $hashes[$entry.path]
        }
    })
}

function Compare-Snapshot {
    param($Recorded, $Actual, [string]$Label)
    $recordedItems = @($Recorded)
    $actualItems = @($Actual)
    $differences = New-Object System.Collections.ArrayList
    if ($recordedItems.Count -ne $actualItems.Count) {
        $null = $differences.Add("count recorded=$($recordedItems.Count) actual=$($actualItems.Count)")
    }
    $count = [Math]::Min($recordedItems.Count, $actualItems.Count)
    for ($index = 0; $index -lt $count; ++$index) {
        if ([string]$recordedItems[$index].path -cne [string]$actualItems[$index].path -or
            [string]$recordedItems[$index].blobObject -cne [string]$actualItems[$index].blobObject -or
            [string]$recordedItems[$index].sha256 -cne [string]$actualItems[$index].sha256) {
            $null = $differences.Add("entry $index differs at '$($actualItems[$index].path)'")
        }
    }
    return [pscustomobject]@{
        Match = ($differences.Count -eq 0)
        Differences = @($differences.ToArray())
        Label = $Label
    }
}

function Get-FileInfo {
    param([string]$Path, [string]$RelativePath)
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { throw "Required file is missing: $RelativePath" }
    $item = Get-Item -LiteralPath $Path
    if ($item.Length -le 0) { throw "Required file is empty: $RelativePath" }
    return [pscustomobject][ordered]@{
        path = $RelativePath
        size = [long]$item.Length
        sha256 = (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
    }
}

function Get-PayloadManifest {
    param([string]$Root)
    if (-not (Test-Path -LiteralPath $Root -PathType Container)) { throw "Payload tree is missing: $Root" }
    $paths = @(Get-ChildItem -LiteralPath $Root -Recurse -Force -File | ForEach-Object {
        $_.FullName.Substring($Root.Length).TrimStart([char[]]"\/").Replace('\', '/')
    })
    [Array]::Sort($paths, [System.StringComparer]::Ordinal)
    return @($paths | ForEach-Object {
        $fullPath = Join-Path $Root ($_.Replace('/', '\'))
        $item = Get-Item -LiteralPath $fullPath
        [pscustomobject][ordered]@{
            path = $_
            size = [long]$item.Length
            sha256 = (Get-FileHash -LiteralPath $fullPath -Algorithm SHA256).Hash.ToLowerInvariant()
        }
    })
}

function Compare-Manifest {
    param($Expected, $Actual)
    $expectedItems = @($Expected)
    $actualItems = @($Actual)
    $differences = New-Object System.Collections.ArrayList
    if ($expectedItems.Count -ne $actualItems.Count) {
        $null = $differences.Add("count expected=$($expectedItems.Count) actual=$($actualItems.Count)")
    }
    $count = [Math]::Min($expectedItems.Count, $actualItems.Count)
    for ($index = 0; $index -lt $count; ++$index) {
        if ([string]$expectedItems[$index].path -cne [string]$actualItems[$index].path -or
            [long]$expectedItems[$index].size -ne [long]$actualItems[$index].size -or
            [string]$expectedItems[$index].sha256 -cne [string]$actualItems[$index].sha256) {
            $null = $differences.Add(("file differs at '{0}' (expected size={1} sha256={2}; actual size={3} sha256={4})" -f `
                $actualItems[$index].path, $expectedItems[$index].size, $expectedItems[$index].sha256,
                $actualItems[$index].size, $actualItems[$index].sha256))
        }
    }
    return [pscustomobject]@{
        Match = ($differences.Count -eq 0)
        ExpectedCount = $expectedItems.Count
        ActualCount = $actualItems.Count
        Differences = @($differences.ToArray())
    }
}

function Get-PeTimestampComparison {
    param([string]$RecordedPath, [string]$RebuiltPath)
    $recorded = [System.IO.File]::ReadAllBytes($RecordedPath)
    $rebuilt = [System.IO.File]::ReadAllBytes($RebuiltPath)
    if ($recorded.Length -lt 64 -or $rebuilt.Length -lt 64) {
        throw 'PE binary is too small to contain a PE header'
    }
    $recordedPe = [BitConverter]::ToInt32($recorded, 0x3C)
    $rebuiltPe = [BitConverter]::ToInt32($rebuilt, 0x3C)
    if ($recordedPe -lt 0 -or $rebuiltPe -lt 0 -or
        $recordedPe + 24 -gt $recorded.Length -or $rebuiltPe + 24 -gt $rebuilt.Length) {
        throw 'PE binary header offset is invalid'
    }
    $recordedSignature = [BitConverter]::ToUInt32($recorded, $recordedPe)
    $rebuiltSignature = [BitConverter]::ToUInt32($rebuilt, $rebuiltPe)
    if ($recordedSignature -ne 0x00004550 -or $rebuiltSignature -ne 0x00004550) {
        throw 'Binary is not a PE file'
    }
    # PE signature (4 bytes) + COFF Machine (2) + NumberOfSections (2)
    # precede TimeDateStamp at PE+8.
    $recordedTimestampOffset = $recordedPe + 8
    $rebuiltTimestampOffset = $rebuiltPe + 8
    $recordedTimestamp = [BitConverter]::ToUInt32($recorded, $recordedTimestampOffset)
    $rebuiltTimestamp = [BitConverter]::ToUInt32($rebuilt, $rebuiltTimestampOffset)

    $normalizedRecorded = [byte[]]$recorded.Clone()
    $normalizedRebuilt = [byte[]]$rebuilt.Clone()
    [Array]::Clear($normalizedRecorded, $recordedTimestampOffset, 4)
    [Array]::Clear($normalizedRebuilt, $rebuiltTimestampOffset, 4)
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try {
        $recordedNormalized = [BitConverter]::ToString($sha.ComputeHash($normalizedRecorded)).Replace('-', '').ToLowerInvariant()
        $rebuiltNormalized = [BitConverter]::ToString($sha.ComputeHash($normalizedRebuilt)).Replace('-', '').ToLowerInvariant()
    } finally {
        $sha.Dispose()
    }
    return [pscustomobject][ordered]@{
        recordedPeTimestamp = '0x{0:X8}' -f $recordedTimestamp
        rebuiltPeTimestamp = '0x{0:X8}' -f $rebuiltTimestamp
        onlyPeTimestampDiffers = ($recorded.Length -eq $rebuilt.Length -and $recordedNormalized -ceq $rebuiltNormalized)
        normalizedRecordedSha256 = $recordedNormalized
        normalizedRebuiltSha256 = $rebuiltNormalized
    }
}

function New-ArtifactComparison {
    param($Recorded, [string]$RecordedFullPath, [string]$RebuiltFullPath)
    $rebuilt = Get-FileInfo -Path $RebuiltFullPath -RelativePath ([string]$Recorded.path)
    $comparison = [pscustomobject][ordered]@{
        recorded = $Recorded
        rebuilt = $rebuilt
        sizeMatch = ([long]$Recorded.size -eq [long]$rebuilt.size)
        hashMatch = ([string]$Recorded.sha256 -ceq [string]$rebuilt.sha256)
        explanation = ''
    }
    if ($comparison.hashMatch) {
        $comparison.explanation = 'Byte-identical to the recorded artifact.'
        return $comparison
    }
    if ($Recorded.path -like '*.exe') {
        $pe = Get-PeTimestampComparison -RecordedPath $RecordedFullPath -RebuiltPath $RebuiltFullPath
        $comparison | Add-Member -NotePropertyName peTimestamp -NotePropertyValue $pe
        if ($pe.onlyPeTimestampDiffers) {
            $comparison.explanation = 'Only the PE TimeDateStamp differs; every other installer byte is identical.'
        } else {
            $comparison.explanation = 'Hashes differ and the installer bytes still differ after normalizing the PE TimeDateStamp; no reproducibility pass is claimed.'
        }
    } else {
        $comparison.explanation = 'Portable hash differs despite the payload comparison; no reproducibility pass is claimed.'
    }
    return $comparison
}

function Quote-Argument {
    param([string]$Value)
    return '"' + $Value.Replace('"', '\"') + '"'
}

function Test-ExactUtcTimestamp {
    param($Value)

    if ($Value -isnot [string]) { return $false }
    $parsed = [DateTime]::MinValue
    $parsedUtc = [DateTime]::TryParseExact(
        $Value,
        'yyyy-MM-ddTHH:mm:ssZ',
        [System.Globalization.CultureInfo]::InvariantCulture,
        [System.Globalization.DateTimeStyles]::AdjustToUniversal,
        [ref]$parsed)
    return ($parsedUtc -and $parsed.Kind -eq [System.DateTimeKind]::Utc)
}

function Get-DescendantProcessIds {
    param([int]$RootProcessId)

    $processes = @(Get-CimInstance -ClassName Win32_Process -ErrorAction Stop)
    $childrenByParent = @{}
    foreach ($process in $processes) {
        $parentId = [int]$process.ParentProcessId
        if (-not $childrenByParent.ContainsKey($parentId)) {
            $childrenByParent[$parentId] = New-Object System.Collections.ArrayList
        }
        $null = $childrenByParent[$parentId].Add([int]$process.ProcessId)
    }

    $pending = New-Object System.Collections.ArrayList
    $null = $pending.Add($RootProcessId)
    $visited = [System.Collections.Generic.HashSet[int]]::new()
    $null = $visited.Add($RootProcessId)
    $descendants = New-Object System.Collections.ArrayList
    while ($pending.Count -gt 0) {
        $parentId = [int]$pending[0]
        $null = $pending.RemoveAt(0)
        if (-not $childrenByParent.ContainsKey($parentId)) { continue }
        foreach ($childId in $childrenByParent[$parentId]) {
            if ($visited.Add([int]$childId)) {
                $null = $descendants.Add([int]$childId)
                $null = $pending.Add([int]$childId)
            }
        }
    }
    return @($descendants.ToArray())
}

function Wait-StageProcessExit {
    param([int[]]$ProcessIds, [int]$WaitSeconds = 5)

    $uniqueIds = @($ProcessIds | Sort-Object -Unique)
    if ($uniqueIds.Count -eq 0) { return '' }
    $watch = [System.Diagnostics.Stopwatch]::StartNew()
    while ($watch.ElapsedMilliseconds -lt ($WaitSeconds * 1000)) {
        $survivors = @($uniqueIds | Where-Object {
            $null -ne (Get-Process -Id $_ -ErrorAction SilentlyContinue)
        })
        if ($survivors.Count -eq 0) { return '' }
        Start-Sleep -Milliseconds 25
    }
    $survivors = @($uniqueIds | Where-Object {
        $null -ne (Get-Process -Id $_ -ErrorAction SilentlyContinue)
    })
    if ($survivors.Count -eq 0) { return '' }
    return "process IDs $($survivors -join ', ') survived the $WaitSeconds-second final wait"
}

function Stop-NativeStageProcessTree {
    param([int]$ProcessId, [int[]]$DescendantIds)

    $errors = New-Object System.Collections.Generic.List[string]
    $descendants = @($DescendantIds | Sort-Object -Unique)
    $cleanup = Stop-ProcessTree -ProcessId $ProcessId -WaitSeconds 5
    if (-not $cleanup.Stopped -or -not [string]::IsNullOrEmpty($cleanup.CleanupError)) {
        $errors.Add($cleanup.CleanupError)
    }
    foreach ($descendantId in $descendants) {
        if ($null -eq (Get-Process -Id $descendantId -ErrorAction SilentlyContinue)) { continue }
        $childCleanup = Stop-ProcessTree -ProcessId $descendantId -WaitSeconds 5
        if (-not $childCleanup.Stopped -or -not [string]::IsNullOrEmpty($childCleanup.CleanupError)) {
            $errors.Add($childCleanup.CleanupError)
        }
    }
    $waitError = Wait-StageProcessExit -ProcessIds (@($ProcessId) + $descendants) -WaitSeconds 5
    if (-not [string]::IsNullOrEmpty($waitError)) { $errors.Add($waitError) }
    $message = $errors -join '; '
    if (-not [string]::IsNullOrEmpty($message)) { $script:NativeStageCleanupFailed = $true }
    return $message
}

function Invoke-NativeStage {
    param([string]$Name, [string]$FileName, [string[]]$Arguments, [string]$WorkingDirectory,
          [int]$TimeoutSeconds = 3600, [hashtable]$Environment = @{},
          [System.Collections.ArrayList]$StageReceipts)

    $argumentText = ConvertTo-ProcessArgumentString -Arguments $Arguments
    $startInfo = [System.Diagnostics.ProcessStartInfo]::new()
    $startInfo.FileName = $FileName
    $startInfo.Arguments = $argumentText
    $startInfo.WorkingDirectory = $WorkingDirectory
    $startInfo.UseShellExecute = $false
    $startInfo.CreateNoWindow = $true
    $startInfo.RedirectStandardOutput = $true
    $startInfo.RedirectStandardError = $true
    foreach ($key in $Environment.Keys) {
        $startInfo.EnvironmentVariables[$key] = [string]$Environment[$key]
    }

    $process = [System.Diagnostics.Process]::new()
    $process.StartInfo = $startInfo
    $startUtc = [DateTime]::UtcNow
    $exitCode = -1
    $started = $false
    $cleanupAttempted = $false
    $stdoutRead = $null
    $stderrRead = $null
    $stageError = ''
    $stage = [ordered]@{
        name = $Name
        command = (Quote-Argument $FileName) + ' ' + $argumentText
        exitCode = -1
        startUtc = $startUtc.ToString('yyyy-MM-ddTHH:mm:ss.fffZ')
        endUtc = ''
        durationSeconds = 0.0
        processId = 0
        timedOut = $false
        stdOut = ''
        stdErr = ''
        cleanupError = ''
        outputError = ''
        startError = ''
        error = ''
    }
    Write-Host "reproducibility: $Name started"
    try {
        $null = $process.Start()
        $started = $true
        $stage.processId = $process.Id
        $stdoutRead = $process.StandardOutput.ReadToEndAsync()
        $stderrRead = $process.StandardError.ReadToEndAsync()
        $deadline = $startUtc.AddSeconds($TimeoutSeconds)
        while (-not $process.HasExited) {
            if ([DateTime]::UtcNow -gt $deadline) {
                $stage.timedOut = $true
                break
            }
            $null = $process.WaitForExit(250)
        }

        if (-not $process.HasExited) {
            $cleanupAttempted = $true
            $descendants = @(Get-DescendantProcessIds -RootProcessId $process.Id)
            $stage.cleanupError = Stop-NativeStageProcessTree -ProcessId $process.Id -DescendantIds $descendants
        } else {
            $null = $process.WaitForExit()
            $exitCode = $process.ExitCode
            $stage.exitCode = $exitCode
            if ($exitCode -ne 0) {
                $cleanupAttempted = $true
                $descendants = @(Get-DescendantProcessIds -RootProcessId $process.Id)
                $stage.cleanupError = Stop-NativeStageProcessTree -ProcessId $process.Id -DescendantIds $descendants
            }
        }
    } catch {
        $stageError = $_.Exception.Message
        if ($started -and -not $cleanupAttempted) {
            $cleanupAttempted = $true
            try {
                $descendants = @(Get-DescendantProcessIds -RootProcessId $process.Id)
            } catch {
                $descendants = @()
                $stage.cleanupError = "could not enumerate stage descendants: $($_.Exception.Message)"
                $script:NativeStageCleanupFailed = $true
            }
            $cleanupError = Stop-NativeStageProcessTree -ProcessId $process.Id -DescendantIds $descendants
            if (-not [string]::IsNullOrEmpty($cleanupError)) {
                $stage.cleanupError = (@($stage.cleanupError, $cleanupError) | Where-Object { -not [string]::IsNullOrEmpty($_) }) -join '; '
            }
        }
    } finally {
        if ($started -and -not $cleanupAttempted -and (-not $process.HasExited -or $exitCode -ne 0)) {
            $cleanupAttempted = $true
            try {
                $descendants = @(Get-DescendantProcessIds -RootProcessId $process.Id)
            } catch {
                $descendants = @()
                $stage.cleanupError = "could not enumerate stage descendants: $($_.Exception.Message)"
                $script:NativeStageCleanupFailed = $true
            }
            $cleanupError = Stop-NativeStageProcessTree -ProcessId $process.Id -DescendantIds $descendants
            if (-not [string]::IsNullOrEmpty($cleanupError)) {
                $stage.cleanupError = (@($stage.cleanupError, $cleanupError) | Where-Object { -not [string]::IsNullOrEmpty($_) }) -join '; '
            }
        }

        $drainErrors = New-Object System.Collections.Generic.List[string]
        if ($null -ne $stdoutRead) {
            if ($stdoutRead.Wait(5000)) {
                try { $stage.stdOut = $stdoutRead.Result } catch { $drainErrors.Add("stdout: $($_.Exception.Message)") }
            } else {
                $drainErrors.Add('stdout did not drain within the bounded wait')
            }
        }
        if ($null -ne $stderrRead) {
            if ($stderrRead.Wait(5000)) {
                try { $stage.stdErr = $stderrRead.Result } catch { $drainErrors.Add("stderr: $($_.Exception.Message)") }
            } else {
                $drainErrors.Add('stderr did not drain within the bounded wait')
            }
        }
        if ($drainErrors.Count -gt 0) { $stage.outputError = $drainErrors -join '; ' }
        if (-not [string]::IsNullOrEmpty($stageError)) { $stage.error = $stageError }
        if ($started -and (Test-ProcessRunning -Process $process)) {
            $stage.cleanupError = (@($stage.cleanupError, 'process is still running after bounded cleanup') |
                Where-Object { -not [string]::IsNullOrEmpty($_) }) -join '; '
            $script:NativeStageCleanupFailed = $true
        }
        if ($stage.timedOut -or -not [string]::IsNullOrEmpty($stage.error) -or
            -not [string]::IsNullOrEmpty($stage.cleanupError) -or
            -not [string]::IsNullOrEmpty($stage.outputError)) {
            $exitCode = -1
        }
        $stage.exitCode = $exitCode
        $endUtc = [DateTime]::UtcNow
        $stage.endUtc = $endUtc.ToString('yyyy-MM-ddTHH:mm:ss.fffZ')
        $stage.durationSeconds = [Math]::Round(($endUtc - $startUtc).TotalSeconds, 3)
        $stageRecord = [pscustomobject]$stage
        if ($null -ne $StageReceipts) { $null = $StageReceipts.Add($stageRecord) }
        $process.Dispose()
    }

    if ($stageRecord.timedOut) { throw "$Name exceeded its $TimeoutSeconds-second deadline" }
    if (-not [string]::IsNullOrEmpty($stageRecord.error)) { throw "$Name failed: $($stageRecord.error)" }
    if (-not [string]::IsNullOrEmpty($stageRecord.cleanupError)) { throw "$Name cleanup failed: $($stageRecord.cleanupError)" }
    if (-not [string]::IsNullOrEmpty($stageRecord.outputError)) { throw "$Name output preservation failed: $($stageRecord.outputError)" }
    if ($stageRecord.exitCode -ne 0) { throw "$Name exited $($stageRecord.exitCode)" }
    Write-Host "reproducibility: $Name passed (exit 0)"
    return $stageRecord
}

function Write-JsonAtomic {
    param([string]$Path, $Value)
    $directory = Split-Path -Parent $Path
    if (-not (Test-Path -LiteralPath $Directory)) {
        $null = New-Item -ItemType Directory -Path $Directory -Force
    }
    $tempPath = $Path + '.tmp'
    try {
        $json = $Value | ConvertTo-Json -Depth 12
        [System.IO.File]::WriteAllText($tempPath, $json, [System.Text.UTF8Encoding]::new($false))
        Move-Item -LiteralPath $tempPath -Destination $Path -Force
    } catch {
        if (Test-Path -LiteralPath $tempPath) { Remove-Item -LiteralPath $tempPath -Force -ErrorAction SilentlyContinue }
        throw
    }
}

function Protect-ErrorMessage {
    param([string]$Message)
    foreach ($name in @('WHISPER_KICK_CLIENT_ID', 'WHISPER_KICK_CLIENT_SECRET')) {
        $value = [Environment]::GetEnvironmentVariable($name)
        if (-not [string]::IsNullOrEmpty($value)) { $Message = $Message.Replace($value, '[REDACTED]') }
    }
    return $Message
}

function Assert-ReleaseCleanBuildEvidence {
    param($Release, [string]$EvidenceRoot = '')
    if ([string]::IsNullOrEmpty($EvidenceRoot)) { $EvidenceRoot = $RepoRoot }
    if ($null -eq $Release.evidenceHead -or $null -eq $Release.cleanBuild -or
        $null -eq $Release.deterministicEnvironment -or $null -eq $Release.buildEvidence) {
        throw 'release.json lacks evidenceHead, cleanBuild, deterministicEnvironment, or buildEvidence'
    }
    if ([string]$Release.evidenceHead -cne [string]$Release.sourceCommit) {
        throw 'release.json evidenceHead differs from sourceCommit'
    }
    if ([string]::IsNullOrWhiteSpace([string]$Release.buildEvidence.path) -or
        [string]::IsNullOrWhiteSpace([string]$Release.buildEvidence.sha256) -or
        [string]::IsNullOrWhiteSpace([string]$Release.buildEvidence.fingerprint)) {
        throw 'release.json buildEvidence receipt is incomplete'
    }
    $previousRoot = $script:CleanBuildEvidenceRoot
    try {
        $script:CleanBuildEvidenceRoot = [System.IO.Path]::GetFullPath($EvidenceRoot)
        $receiptPath = Resolve-ReceiptEvidencePath -RelativePath ([string]$Release.buildEvidence.path)
        $verified = Assert-CanonicalBuildReceipt -Root (Join-Path $EvidenceRoot 'build') -Path $receiptPath `
            -ExpectedHash ([string]$Release.buildEvidence.sha256) -SourceCommit ([string]$Release.sourceCommit) `
            -EvidenceHead ([string]$Release.evidenceHead)
        if ([string]$verified.Fingerprint -cne [string]$Release.buildEvidence.fingerprint) {
            throw 'release.json buildEvidence fingerprint differs from the canonical Ninja/RCC evidence'
        }
    } finally {
        $script:CleanBuildEvidenceRoot = $previousRoot
    }
    return [pscustomobject][ordered]@{
        Match = $true
        Fingerprint = [string]$Release.buildEvidence.fingerprint
    }
}

function Get-Provenance($Release) {
    $sourceCommit = Resolve-Commit -Requested ([string]$Release.sourceCommit) -Label 'source'
    $head = Get-Head
    $ancestor = Invoke-Git -Arguments @('-C', $RepoRoot, 'merge-base', '--is-ancestor', $sourceCommit, $head)
    if ($ancestor.ExitCode -ne 0) { throw "sourceCommit '$sourceCommit' is not an ancestor of HEAD '$head'" }

    Assert-ReleasePolicy $Release
    $records = Get-DeltaRecords -FromCommit $sourceCommit -ToCommit $head
    $changedPaths = Get-DeltaPaths -Records $records
    $payloadChanges = @($changedPaths | Where-Object {
        $path = $_
        foreach ($root in $ProtectedPayloadInputs) { if (Test-PathUnderRoot -Path $path -Root $root) { return $true } }
        return $false
    })
    $toolingChanges = @($changedPaths | Where-Object {
        $path = $_
        foreach ($root in $ProtectedReleaseTooling) { if (Test-PathUnderRoot -Path $path -Root $root) { return $true } }
        return $false
    })
    $allowed = @($changedPaths | Where-Object { Test-AllowedPath -Path $_ })
    $unexpected = @($changedPaths | Where-Object { -not (Test-AllowedPath -Path $_) })

    $payloadSnapshot = Get-GitSnapshot -Commit $head -Roots $ProtectedPayloadInputs
    $toolingSnapshot = Get-GitSnapshot -Commit $head -Roots $ProtectedReleaseTooling
    $payloadSnapshotComparison = Compare-Snapshot -Recorded $Release.payloadInputSnapshot `
        -Actual $payloadSnapshot -Label 'payload input snapshot'
    $toolingSnapshotComparison = Compare-Snapshot -Recorded $Release.releaseToolingSnapshot `
        -Actual $toolingSnapshot -Label 'release tooling snapshot'

    $status = Invoke-Git -Arguments (@('-C', $RepoRoot, 'status', '--porcelain=v1', '--untracked-files=all', '--') + $ProtectedPaths)
    Assert-Git $status 'inspect protected release inputs'

    $environmentPath = Resolve-RepoPath -RelativePath ([string]$Release.environmentReceipt.path)
    if (-not (Test-Path -LiteralPath $environmentPath -PathType Leaf)) { throw 'Recorded environment receipt is missing' }
    $environmentHash = (Get-FileHash -LiteralPath $environmentPath -Algorithm SHA256).Hash.ToLowerInvariant()
    $environmentMatch = $environmentHash -ceq [string]$Release.environmentReceipt.sha256
    if (-not $environmentMatch) { throw 'Recorded environment receipt hash differs from release.json' }
    $cleanBuildEvidence = Assert-ReleaseCleanBuildEvidence -Release $Release -EvidenceRoot $RepoRoot

    return [pscustomobject][ordered]@{
        SourceCommit = $sourceCommit
        Head = $head
        SourceCommitIsAncestor = $true
        SourceDiffEmpty = ($payloadChanges.Count -eq 0)
        ReleaseToolingDiffEmpty = ($toolingChanges.Count -eq 0)
        PayloadInputSnapshotMatch = $payloadSnapshotComparison.Match
        ReleaseToolingSnapshotMatch = $toolingSnapshotComparison.Match
        ComparedPayloadInputs = @($ProtectedPayloadInputs)
        ComparedReleaseTooling = @($ProtectedReleaseTooling)
        AllowedDelta = @($allowed)
        UnexpectedDelta = @($unexpected)
        ToolingDelta = @($allowed)
        Delta = @($records)
        PayloadChanges = @($payloadChanges)
        ReleaseToolingChanges = @($toolingChanges)
        SnapshotDifferences = @($payloadSnapshotComparison.Differences + $toolingSnapshotComparison.Differences)
        ProtectedWorktreeClean = ($status.Output.Count -eq 0)
        ProtectedWorktreeStatus = @($status.Output)
        EnvironmentPath = $environmentPath
        EnvironmentHash = $environmentHash
        EnvironmentReceiptMatch = $true
        BuildEvidenceMatch = $cleanBuildEvidence.Match
        BuildEvidenceFingerprint = $cleanBuildEvidence.Fingerprint
    }
}

function Invoke-NativeStageValidation {
    $tempRoot = Join-Path ([System.IO.Path]::GetTempPath()) (
        'whisper-repro-stage-' + [Guid]::NewGuid().ToString('N'))
    $null = New-Item -ItemType Directory -Path $tempRoot
    $childPidPath = Join-Path $tempRoot 'child.pid'
    $parentPid = 0
    $childPid = 0
    try {
        $childCommand = 'Start-Sleep -Seconds 60'
        $encodedChildCommand = [Convert]::ToBase64String(
            [System.Text.Encoding]::Unicode.GetBytes($childCommand))
        $escapedPidPath = $childPidPath.Replace("'", "''")
        $parentScript = @"
`$childStart = [System.Diagnostics.ProcessStartInfo]::new()
`$childStart.FileName = (Join-Path `$PSHOME 'powershell.exe')
`$childStart.Arguments = '-NoProfile -EncodedCommand $encodedChildCommand'
`$childStart.UseShellExecute = `$false
`$childStart.CreateNoWindow = `$true
`$child = [System.Diagnostics.Process]::Start(`$childStart)
[System.IO.File]::WriteAllText('$escapedPidPath', [string]`$child.Id)
Write-Output 'stage-parent-stdout'
[Console]::Out.Flush()
Write-Error 'stage-parent-stderr'
[Console]::Error.Flush()
Start-Sleep -Seconds 60
"@
        $stageReceipts = New-Object System.Collections.ArrayList
        $stageException = ''
        try {
            $null = Invoke-NativeStage -Name 'validation-timeout' `
                -FileName (Join-Path $PSHOME 'powershell.exe') `
                -Arguments @('-NoProfile', '-Command', $parentScript) `
                -WorkingDirectory $tempRoot -TimeoutSeconds 2 -StageReceipts $stageReceipts
        } catch {
            $stageException = $_.Exception.Message
        }
        if ($stageReceipts.Count -ne 1) { throw 'timeout stage did not write exactly one receipt' }
        $stage = $stageReceipts[0]
        $parentPid = [int]$stage.processId
        if (Test-Path -LiteralPath $childPidPath -PathType Leaf) {
            $childPid = [int](Get-Content -LiteralPath $childPidPath -Raw).Trim()
        }
        $failures = New-Object System.Collections.Generic.List[string]
        if (-not $stage.timedOut) { $failures.Add('timeout was not reported') }
        if ($stage.exitCode -ne -1) { $failures.Add('timeout exit code was not failed') }
        if ($stageException -notmatch 'exceeded its 2-second deadline') { $failures.Add('deadline exception was not preserved') }
        if (-not [string]::IsNullOrEmpty($stage.cleanupError)) { $failures.Add($stage.cleanupError) }
        if (-not [string]::IsNullOrEmpty($stage.outputError)) { $failures.Add($stage.outputError) }
        if (-not [string]::IsNullOrEmpty($stage.startError)) { $failures.Add($stage.startError) }
        if (-not [string]::IsNullOrEmpty($stage.error)) { $failures.Add($stage.error) }
        if ($parentPid -le 0 -or $childPid -le 0) { $failures.Add('parent or child PID was not recorded') }
        if (-not $stage.stdOut.Contains('stage-parent-stdout')) { $failures.Add('stdout was not preserved') }
        if (-not $stage.stdErr.Contains('stage-parent-stderr')) { $failures.Add('stderr was not preserved') }
        if (-not (Test-ProcessGone -ProcessId $parentPid)) { $failures.Add("parent PID $parentPid survived") }
        if (-not (Test-ProcessGone -ProcessId $childPid)) { $failures.Add("child PID $childPid survived") }
        if ($failures.Count -ne 0) {
            throw (($failures + @("stdout=[$($stage.stdOut)]", "stderr=[$($stage.stdErr)]")) -join '; ')
        }
        Write-Output "PASS: native-stage timeout killed and final-waited parent PID $parentPid and child PID $childPid before disposal"
        Write-Output 'PASS: failed native-stage stdout/stderr and cleanup verdict were preserved in its receipt'

        $nonzeroCommand = "Write-Output 'nonzero-stdout'; [Console]::Out.Flush(); Write-Error 'nonzero-stderr'; [Console]::Error.Flush(); exit 7"
        $nonzeroReceipts = New-Object System.Collections.ArrayList
        $nonzeroException = ''
        try {
            $null = Invoke-NativeStage -Name 'validation-nonzero' `
                -FileName (Join-Path $PSHOME 'powershell.exe') `
                -Arguments @('-NoProfile', '-Command', $nonzeroCommand) `
                -WorkingDirectory $tempRoot -TimeoutSeconds 10 -StageReceipts $nonzeroReceipts
        } catch {
            $nonzeroException = $_.Exception.Message
        }
        if ($nonzeroReceipts.Count -ne 1) { throw 'non-zero stage did not write exactly one receipt' }
        $nonzero = $nonzeroReceipts[0]
        if ($nonzero.exitCode -ne 7 -or $nonzeroException -notmatch 'exited 7') {
            throw 'non-zero stage exit was not preserved'
        }
        if (-not $nonzero.stdOut.Contains('nonzero-stdout') -or
            -not $nonzero.stdErr.Contains('nonzero-stderr') -or
            -not [string]::IsNullOrEmpty($nonzero.cleanupError) -or
            -not [string]::IsNullOrEmpty($nonzero.outputError)) {
            throw 'non-zero stage output or cleanup receipt is incomplete'
        }
        Write-Output 'PASS: non-zero native-stage exit and asynchronous output were preserved'
    } finally {
        if ($childPid -gt 0) { $null = Stop-ProcessTree -ProcessId $childPid -WaitSeconds 5 }
        if ($parentPid -gt 0) { $null = Stop-ProcessTree -ProcessId $parentPid -WaitSeconds 5 }
        if (($parentPid -le 0 -or (Test-ProcessGone -ProcessId $parentPid)) -and
            ($childPid -le 0 -or (Test-ProcessGone -ProcessId $childPid))) {
            Remove-Item -LiteralPath $tempRoot -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
}

function Get-ProtectedReleaseToolingArray {
    param([string]$Path)
    $fullPath = [System.IO.Path]::GetFullPath($Path)
    $tokens = $null
    $parseErrors = $null
    $ast = [System.Management.Automation.Language.Parser]::ParseFile(
        $fullPath, [ref]$tokens, [ref]$parseErrors)
    if (@($parseErrors).Count -ne 0) {
        throw "PowerShell parse failure in $fullPath`: $($parseErrors -join ' | ')"
    }
    $assignments = @($ast.FindAll({ param($node)
        $node -is [System.Management.Automation.Language.AssignmentStatementAst] -and
        $node.Left.Extent.Text -ceq '$ProtectedReleaseTooling'
    }, $true))
    if ($assignments.Count -ne 1) {
        throw "$fullPath must contain exactly one ProtectedReleaseTooling assignment"
    }
    $array = $assignments[0].Right
    if ($array -is [System.Management.Automation.Language.CommandExpressionAst]) {
        $array = $array.Expression
    }
    if ($array -isnot [System.Management.Automation.Language.ArrayExpressionAst]) {
        throw "$fullPath ProtectedReleaseTooling must be a literal array"
    }
    $variables = @($array.FindAll({ param($node)
        $node -is [System.Management.Automation.Language.VariableExpressionAst]
    }, $true))
    $commands = @($array.FindAll({ param($node)
        $node -is [System.Management.Automation.Language.CommandAst]
    }, $true))
    if ($variables.Count -ne 0 -or $commands.Count -ne 0) {
        throw "$fullPath ProtectedReleaseTooling contains a non-literal expression"
    }
    $items = @($array.FindAll({ param($node)
        $node -is [System.Management.Automation.Language.StringConstantExpressionAst]
    }, $true) | ForEach-Object { $_.Value })
    if ($items.Count -eq 0) {
        throw "$fullPath ProtectedReleaseTooling is empty"
    }
    return @($items)
}

function Assert-ProtectedReleaseToolingParity {
    param([string]$CurrentScriptPath = '')
    if ([string]::IsNullOrWhiteSpace($CurrentScriptPath)) { $CurrentScriptPath = $PSCommandPath }
    $expected = @(Get-ProtectedReleaseToolingArray -Path $CurrentScriptPath)
    $buildRelease = @(Get-ProtectedReleaseToolingArray -Path (Join-Path $RepoRoot 'deploy\build-release.ps1'))
    $releaseEvidence = @(Get-ProtectedReleaseToolingArray -Path (Join-Path $RepoRoot 'tests\release-evidence.ps1'))
    $closeStress = @(Get-ProtectedReleaseToolingArray -Path (Join-Path $RepoRoot 'tests\close-stress.ps1'))
    Assert-StringArray -Actual $buildRelease -Expected $expected -Label 'build-release protected tooling parity'
    Assert-StringArray -Actual $releaseEvidence -Expected $expected -Label 'release-evidence protected tooling parity'
    Assert-StringArray -Actual $closeStress -Expected $expected -Label 'close-stress protected tooling parity'
    $runnerIndex = [Array]::IndexOf([string[]]$expected, 'tests/process-runner.ps1')
    $evidenceIndex = [Array]::IndexOf([string[]]$expected, 'tests/release-evidence.ps1')
    if ($runnerIndex -lt 0 -or $evidenceIndex -lt 0 -or $runnerIndex -ge $evidenceIndex) {
        throw 'process-runner must precede release-evidence in ProtectedReleaseTooling'
    }
    Write-Output 'PASS: all four ProtectedReleaseTooling arrays match in membership and ordinal order'
}

function Invoke-ReproducibilityValidation {
    $canonicalReleasePath = [System.IO.Path]::GetFullPath((Join-Path $RepoRoot 'build\release\release.json'))
    $canonicalReceiptPath = [System.IO.Path]::GetFullPath((Join-Path $RepoRoot 'build\release\reproducibility.json'))
    if ($ReleaseJsonPath -cne $canonicalReleasePath -or $OutputPath -cne $canonicalReceiptPath) {
        throw '-ValidateOnly uses the canonical build/release/release.json and reproducibility.json baseline paths'
    }

    $timestampCases = @(
        @{ name = 'valid exact UTC'; value = '2026-11-28T04:54:02Z'; expected = $true },
        @{ name = 'month-as-minutes'; value = '2026-11-28T04:11:SZ'; expected = $false },
        @{ name = 'missing Z'; value = '2026-11-28T04:11:47'; expected = $false },
        @{ name = 'invalid date'; value = '2026-02-30T04:11:47Z'; expected = $false },
        @{ name = 'non-UTC offset'; value = '2026-11-28T04:11:47+00:00'; expected = $false }
    )
    foreach ($case in $timestampCases) {
        $actual = Test-ExactUtcTimestamp -Value $case.value
        if ($actual -ne $case.expected) { throw "timestamp control failed: $($case.name)" }
        Write-Output "PASS: timestamp control $($case.name) classified correctly"
    }
    $writtenTimestamp = [DateTime]::UtcNow.ToString('yyyy-MM-ddTHH:mm:ssZ')
    if (-not (Test-ExactUtcTimestamp -Value $writtenTimestamp)) { throw 'completedUtc writer produced an invalid timestamp' }
    $source = Get-Content -LiteralPath $PSCommandPath -Raw
    $expectedWriter = '$receipt.completedUtc = [DateTime]::UtcNow.ToString(''yyyy-MM-ddTHH:mm:ssZ'')'
    if (-not $source.Contains($expectedWriter)) { throw 'completedUtc writer is not the exact lowercase-mm UTC format' }
    Write-Output 'PASS: completedUtc writer uses exact lowercase-mm UTC and round-trips through the validator'

    if ($ProtectedReleaseTooling -cnotcontains 'tests/process-runner.ps1') {
        throw 'revised ProtectedReleaseTooling lacks tests/process-runner.ps1'
    }
    Assert-ProtectedReleaseToolingParity
    $release = Get-Content -LiteralPath $ReleaseJsonPath -Raw | ConvertFrom-Json
    $oldPolicy = @($release.allowedDeltaPolicy.protectedReleaseTooling)
    if ($oldPolicy -ccontains 'tests/process-runner.ps1') {
        throw 'old release.json already contains the revised process-runner policy'
    }
    Write-Output 'PASS: old release policy lacks the runner while revised ProtectedReleaseTooling includes it'

    $sourceCommit = Resolve-Commit -Requested ([string]$release.sourceCommit) -Label 'source'
    $head = Get-Head
    $ancestor = Invoke-Git -Arguments @('-C', $RepoRoot, 'merge-base', '--is-ancestor', $sourceCommit, $head)
    Assert-Git $ancestor 'validate sourceCommit ancestry for stale-provenance control'
    $records = Get-DeltaRecords -FromCommit $sourceCommit -ToCommit $head
    $changedPaths = Get-DeltaPaths -Records $records
    $payloadChanges = @($changedPaths | Where-Object {
        foreach ($root in $ProtectedPayloadInputs) {
            if (Test-PathUnderRoot -Path $_ -Root $root) { return $true }
        }
        return $false
    })
    if ($payloadChanges.Count -eq 0) { throw 'sourceCommit..HEAD has no protected payload changes' }
    Write-Output "PASS: sourceCommit..HEAD contains $($payloadChanges.Count) protected payload change(s)"

    Invoke-NativeStageValidation

    $beforeHash = (Get-FileHash -LiteralPath $OutputPath -Algorithm SHA256).Hash.ToLowerInvariant()
    $child = Invoke-BoundedProcess -FileName (Join-Path $PSHOME 'powershell.exe') `
        -ArgumentList @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $PSCommandPath, '-VerifyOnly') `
        -WorkingDirectory $RepoRoot -TimeoutSeconds 120 -CleanupWaitSeconds 5 -OutputDrainSeconds 5
    $output = $child.StdOut + "`n" + $child.StdErr
    if ($child.TimedOut -or -not [string]::IsNullOrEmpty($child.CleanupError) -or
        -not [string]::IsNullOrEmpty($child.StartError) -or
        -not [string]::IsNullOrEmpty($child.OutputError)) {
        throw "bounded VerifyOnly child failed: $output"
    }
    if ($child.ExitCode -eq 0) { throw 'real VerifyOnly unexpectedly passed before the 05-38 rebuild' }
    $passLines = @($output -split '\r?\n' | Where-Object { $_ -match '^\s*PASS:' })
    if ($passLines.Count -ne 0) { throw 'real VerifyOnly emitted a PASS line' }
    $failureLines = @($output -split '\r?\n' | Where-Object { $_ -cmatch '^reproducibility: FAILED' })
    $expectedFailure = 'reproducibility: FAILED - protected tooling policy count differs'
    if ($failureLines.Count -ne 1 -or $failureLines[0] -cne $expectedFailure) {
        throw ("real VerifyOnly refusal did not match the exact stale-provenance diagnostic: " + ($failureLines -join ' | '))
    }
    $afterHash = (Get-FileHash -LiteralPath $OutputPath -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($afterHash -cne $beforeHash) { throw 'real VerifyOnly changed the reproducibility receipt' }
    Write-Output "PASS: real VerifyOnly refused with the exact stale-policy diagnostic and unchanged receipt hash $afterHash"
}

if ($ValidateOnly -and $VerifyOnly) {
    Write-Output 'reproducibility: FAILED - -ValidateOnly cannot be combined with -VerifyOnly'
    exit 1
}
if ($ValidateOnly) {
    try {
        Invoke-ReproducibilityValidation
        Write-Output 'PASS: reproducibility validation-only controls completed without a rebuild'
        exit 0
    } catch {
        Write-Output ('reproducibility: FAILED - ' + (Protect-ErrorMessage -Message $_.Exception.Message))
        exit 1
    }
}

$receipt = [ordered]@{
    schemaVersion = 1
    status = 'failed'
    mode = $(if ($VerifyOnly) { 'verify-only' } else { 'full-rebuild' })
    sourceCommit = ''
    sourceCommitIsAncestor = $false
    headAtVerification = ''
    sourceDiffEmpty = $false
    releaseToolingDiffEmpty = $false
    payloadInputSnapshotMatch = $false
    releaseToolingSnapshotMatch = $false
    comparedPayloadInputs = @($ProtectedPayloadInputs)
    comparedReleaseTooling = @($ProtectedReleaseTooling)
    allowedDelta = @()
    unexpectedDelta = @()
    toolingDelta = @()
    environmentReceiptMatch = $false
    buildEvidenceMatch = $false
    canonicalBuildEvidenceFingerprint = ''
    rebuiltBuildEvidenceFingerprint = ''
    deployOk = $false
    smokeExitCode = $null
    payloadManifestMatch = $false
    artifacts = @{}
    temporaryTree = ''
    temporaryTreeRemoved = $false
    stages = New-Object System.Collections.ArrayList
    error = ''
}
$evidenceWritten = $false
$tempTree = ''

try {
    if (-not (Test-Path -LiteralPath $ReleaseJsonPath -PathType Leaf)) { throw "release.json is missing: $ReleaseJsonPath" }
    $release = Get-Content -LiteralPath $ReleaseJsonPath -Raw | ConvertFrom-Json
    if ([int]$release.schemaVersion -ne 1 -or $release.status -ne 'complete') {
        throw 'release.json is not a complete schema-version-1 receipt'
    }
    $provenance = Get-Provenance $release
    $receipt.sourceCommit = $provenance.SourceCommit
    $receipt.sourceCommitIsAncestor = $provenance.SourceCommitIsAncestor
    $receipt.headAtVerification = $provenance.Head
    $receipt.sourceDiffEmpty = $provenance.SourceDiffEmpty
    $receipt.releaseToolingDiffEmpty = $provenance.ReleaseToolingDiffEmpty
    $receipt.payloadInputSnapshotMatch = $provenance.PayloadInputSnapshotMatch
    $receipt.releaseToolingSnapshotMatch = $provenance.ReleaseToolingSnapshotMatch
    $receipt.allowedDelta = $provenance.AllowedDelta
    $receipt.unexpectedDelta = $provenance.UnexpectedDelta
    $receipt.toolingDelta = $provenance.ToolingDelta
    $receipt.environmentReceipt = [pscustomobject][ordered]@{
        path = [string]$release.environmentReceipt.path
        sha256 = $provenance.EnvironmentHash
    }
    $receipt.environmentReceiptMatch = $provenance.EnvironmentReceiptMatch
    $receipt.buildEvidenceMatch = $provenance.BuildEvidenceMatch
    $receipt.canonicalBuildEvidenceFingerprint = $provenance.BuildEvidenceFingerprint
    $receipt['delta'] = $provenance.Delta
    $receipt['protectedWorktreeClean'] = $provenance.ProtectedWorktreeClean

    if ($provenance.UnexpectedDelta.Count -ne 0) {
        throw ('Later delta outside release policy: ' + ($provenance.UnexpectedDelta -join ', '))
    }
    if (-not $provenance.SourceDiffEmpty) {
        throw ('Protected payload changed after sourceCommit: ' + ($provenance.PayloadChanges -join ', '))
    }
    if (-not $provenance.ReleaseToolingDiffEmpty) {
        throw ('Protected release tooling changed after sourceCommit: ' + ($provenance.ReleaseToolingChanges -join ', '))
    }
    if (-not $provenance.PayloadInputSnapshotMatch -or -not $provenance.ReleaseToolingSnapshotMatch) {
        throw ('Protected snapshot mismatch: ' + ($provenance.SnapshotDifferences -join '; '))
    }
    if (-not $provenance.ProtectedWorktreeClean) {
        throw ('Protected payload/tooling has working-tree changes: ' + ($provenance.ProtectedWorktreeStatus -join ' | '))
    }

    $recordedPortablePath = Resolve-RepoPath -RelativePath ([string]$release.artifacts.portable.path)
    $recordedSetupPath = Resolve-RepoPath -RelativePath ([string]$release.artifacts.setup.path)
    $recordedPortable = Get-FileInfo -Path $recordedPortablePath -RelativePath ([string]$release.artifacts.portable.path)
    $recordedSetup = Get-FileInfo -Path $recordedSetupPath -RelativePath ([string]$release.artifacts.setup.path)
    if ($recordedPortable.sha256 -cne [string]$release.artifacts.portable.sha256 -or
        $recordedPortable.size -ne [long]$release.artifacts.portable.size) {
        throw 'Recorded portable artifact differs from release.json'
    }
    if ($recordedSetup.sha256 -cne [string]$release.artifacts.setup.sha256 -or
        $recordedSetup.size -ne [long]$release.artifacts.setup.size) {
        throw 'Recorded setup artifact differs from release.json'
    }

    if ($VerifyOnly) {
        if (-not (Test-Path -LiteralPath $OutputPath -PathType Leaf)) { throw "Reproducibility receipt is missing: $OutputPath" }
        $existing = Get-Content -LiteralPath $OutputPath -Raw | ConvertFrom-Json
        if ([int]$existing.schemaVersion -ne 1 -or $existing.status -ne 'complete') {
            throw 'Reproducibility receipt is not complete'
        }
        if (-not (Test-ExactUtcTimestamp -Value $existing.completedUtc)) {
            throw 'Reproducibility receipt completedUtc is not an exact valid UTC timestamp'
        }
        if ([string]$existing.sourceCommit -cne $provenance.SourceCommit -or
            -not $existing.sourceCommitIsAncestor -or -not $existing.sourceDiffEmpty -or
            -not $existing.releaseToolingDiffEmpty -or -not $existing.payloadInputSnapshotMatch -or
            -not $existing.releaseToolingSnapshotMatch -or -not $existing.environmentReceiptMatch -or
            -not $existing.buildEvidenceMatch -or [int]$existing.smokeExitCode -ne 0 -or -not $existing.payloadManifestMatch) {
            throw 'Reproducibility receipt has a failed or mismatched provenance gate'
        }
        if (-not $existing.deployOk) { throw 'Reproducibility receipt has a failed deploy gate' }
        if ([string]$existing.canonicalBuildEvidenceFingerprint -cne [string]$provenance.BuildEvidenceFingerprint -or
            [string]$existing.rebuiltBuildEvidenceFingerprint -cne [string]$provenance.BuildEvidenceFingerprint) {
            throw 'Reproducibility receipt clean-build fingerprints are missing or mismatched'
        }
        Assert-StringArray -Actual $existing.comparedPayloadInputs -Expected $ProtectedPayloadInputs -Label 'receipt payload inputs'
        Assert-StringArray -Actual $existing.comparedReleaseTooling -Expected $ProtectedReleaseTooling -Label 'receipt release tooling'
        if (@($existing.unexpectedDelta).Count -ne 0) { throw 'Reproducibility receipt contains an unexpected delta' }
        $recordedHead = Resolve-Commit -Requested ([string]$existing.headAtVerification) -Label 'receipt evidence'
        $headAncestor = Invoke-Git -Arguments @('-C', $RepoRoot, 'merge-base', '--is-ancestor', $recordedHead, $provenance.Head)
        if ($headAncestor.ExitCode -ne 0) { throw 'Receipt evidence HEAD is not ancestral to current HEAD' }
        $laterRecords = Get-DeltaRecords -FromCommit $recordedHead -ToCommit $provenance.Head
        $laterPaths = Get-DeltaPaths -Records $laterRecords
        $laterUnexpected = @($laterPaths | Where-Object { -not (Test-AllowedPath -Path $_) })
        if ($laterUnexpected.Count -ne 0) { throw ('Post-receipt delta outside policy: ' + ($laterUnexpected -join ', ')) }
        foreach ($path in @($existing.toolingDelta)) {
            if (-not (Test-AllowedPath -Path ([string]$path))) { throw "Receipt toolingDelta is outside policy: $path" }
        }
        foreach ($name in @('portable', 'setup')) {
            $comparison = $existing.artifacts.$name
            if ($null -eq $comparison -or [string]::IsNullOrWhiteSpace([string]$comparison.explanation)) {
                throw "Receipt lacks an explicit $name comparison"
            }
            if (-not $comparison.hashMatch) { throw "Receipt $name artifact is not byte-identical" }
            if (-not $comparison.sizeMatch) { throw "Receipt $name artifact size differs" }
        }
        Write-Output "PASS: reproducibility receipt verified at HEAD $($provenance.Head)"
        exit 0
    }

    $credentialInclude = Join-Path $RepoRoot 'cmake\local-credentials.cmake'
    $credentialIncludePresent = Test-Path -LiteralPath $credentialInclude -PathType Leaf
    $credentialEnvironmentPresent = -not [string]::IsNullOrWhiteSpace($env:WHISPER_KICK_CLIENT_ID) -and
        -not [string]::IsNullOrWhiteSpace($env:WHISPER_KICK_CLIENT_SECRET)
    if (-not $credentialIncludePresent -and -not $credentialEnvironmentPresent) {
        throw 'Precondition not met: cmake/local-credentials.cmake or both WHISPER_KICK_CLIENT_ID and WHISPER_KICK_CLIENT_SECRET is required for an identical release build'
    }
    $environment = Get-Content -LiteralPath $provenance.EnvironmentPath -Raw | ConvertFrom-Json
    $cmakeEntry = @($environment.toolchain | Where-Object { $_.id -eq 'cmake' })
    if ($cmakeEntry.Count -ne 1 -or -not $cmakeEntry[0].present) { throw 'Environment receipt lacks a present CMake entry' }
    $cmakePath = [string]$cmakeEntry[0].probePath
    if (-not (Test-Path -LiteralPath $cmakePath -PathType Leaf)) { throw 'Recorded CMake executable is missing' }
    $epochResult = Invoke-Git -Arguments @('-C', $RepoRoot, 'show', '-s', '--format=%ct', $provenance.SourceCommit)
    Assert-Git $epochResult 'resolve source commit epoch'
    $epoch = $epochResult.Output[0].Trim()
    if ($epoch -notmatch '^\d+$') { throw "source commit epoch is not an integer: $epoch" }
    $deterministicEnvironment = @{ SOURCE_DATE_EPOCH = $epoch; QT_HASH_SEED = '0' }
    $receipt.deterministicEnvironment = [pscustomobject][ordered]@{
        sourceDateEpoch = $epoch
        qtHashSeed = '0'
    }

    $tempParent = if ([string]::IsNullOrWhiteSpace($TempRoot)) { [System.IO.Path]::GetTempPath() } else { $TempRoot }
    if (-not (Test-Path -LiteralPath $tempParent -PathType Container)) { $null = New-Item -ItemType Directory -Path $tempParent -Force }
    $tempTree = Join-Path $tempParent ('whisper-repro-' + [Guid]::NewGuid().ToString('N'))
    $sourceTree = Join-Path $tempTree 'source'
    $gitDir = Join-Path $tempTree 'git'
    $archivePath = Join-Path $tempTree 'source.zip'
    $null = New-Item -ItemType Directory -Path $sourceTree -Force
    $receipt.temporaryTree = $tempTree

    $archive = Invoke-Git -Arguments @('-C', $RepoRoot, '-c', 'core.autocrlf=false', 'archive', '--format=zip', ('--output=' + $archivePath), $provenance.SourceCommit)
    Assert-Git $archive 'export recorded source commit'
    Expand-Archive -LiteralPath $archivePath -DestinationPath $sourceTree -Force
    Remove-Item -LiteralPath $archivePath -Force

    $commonDirResult = Invoke-Git -Arguments @('-C', $RepoRoot, 'rev-parse', '--git-common-dir')
    Assert-Git $commonDirResult 'resolve Git object directory'
    $commonDir = $commonDirResult.Output[0]
    if (-not [System.IO.Path]::IsPathRooted($commonDir)) { $commonDir = Join-Path $RepoRoot $commonDir }
    $objectsDir = [System.IO.Path]::GetFullPath((Join-Path $commonDir 'objects'))
    $init = Invoke-Git -Arguments @('init', '--bare', $gitDir)
    Assert-Git $init 'initialize temporary Git metadata'
    $alternates = Join-Path $gitDir 'objects\info\alternates'
    $null = New-Item -ItemType Directory -Path (Split-Path -Parent $alternates) -Force
    [System.IO.File]::WriteAllText($alternates, $objectsDir + "`n", [System.Text.UTF8Encoding]::new($false))
    $symbolic = Invoke-Git -Arguments @('--git-dir', $gitDir, 'symbolic-ref', 'HEAD', 'refs/heads/reproducibility')
    Assert-Git $symbolic 'set temporary HEAD'
    $update = Invoke-Git -Arguments @('--git-dir', $gitDir, 'update-ref', 'refs/heads/reproducibility', $provenance.SourceCommit)
    Assert-Git $update 'bind temporary HEAD to recorded source commit'
    $readTree = Invoke-Git -Arguments @('--git-dir', $gitDir, 'read-tree', $provenance.SourceCommit)
    Assert-Git $readTree 'populate temporary index from recorded source commit'
    $gitEnvironment = @{ GIT_DIR = $gitDir; GIT_WORK_TREE = $sourceTree }

    $environmentDestination = Resolve-TreePath -TreeRoot $sourceTree -RelativePath ([string]$release.environmentReceipt.path)
    $null = New-Item -ItemType Directory -Path (Split-Path -Parent $environmentDestination) -Force
    Copy-Item -LiteralPath $provenance.EnvironmentPath -Destination $environmentDestination -Force
    $receipt.environmentReceiptCopied = $true
    if ($credentialIncludePresent) {
        $credentialDestination = Join-Path $sourceTree 'cmake\local-credentials.cmake'
        $null = New-Item -ItemType Directory -Path (Split-Path -Parent $credentialDestination) -Force
        Copy-Item -LiteralPath $credentialInclude -Destination $credentialDestination -Force
    }
    $receipt.localCredentialIncludeCopied = $credentialIncludePresent
    $receipt.credentialEnvironmentPresent = $credentialEnvironmentPresent

    $null = Invoke-NativeStage -Name 'configure' -FileName $cmakePath `
        -Arguments @('--preset', 'default') -WorkingDirectory $sourceTree -TimeoutSeconds 600 `
        -Environment $deterministicEnvironment -StageReceipts $receipt.stages
    $null = Invoke-NativeStage -Name 'build' -FileName $cmakePath `
        -Arguments @('--build', '--preset', 'default', '--target', 'Whisper') -WorkingDirectory $sourceTree -TimeoutSeconds 3600 `
        -Environment $deterministicEnvironment -StageReceipts $receipt.stages
    $releaseEnvironment = $gitEnvironment + $deterministicEnvironment
    $null = Invoke-NativeStage -Name 'deploy' -FileName 'powershell' `
        -Arguments @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $sourceTree 'deploy\deploy.ps1'), '-SourceCommit', $provenance.SourceCommit) `
        -WorkingDirectory $sourceTree -TimeoutSeconds 1200 -Environment $releaseEnvironment -StageReceipts $receipt.stages
    $null = Invoke-NativeStage -Name 'release' -FileName 'powershell' `
        -Arguments @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $sourceTree 'deploy\build-release.ps1'), '-SourceCommit', $provenance.SourceCommit) `
        -WorkingDirectory $sourceTree -TimeoutSeconds 3600 -Environment $releaseEnvironment -StageReceipts $receipt.stages

    $rebuiltReleasePath = Join-Path $sourceTree 'build\release\release.json'
    $rebuiltDeployPath = Join-Path $sourceTree 'build\release\deploy-receipt.json'
    if (-not (Test-Path -LiteralPath $rebuiltReleasePath -PathType Leaf)) { throw 'Clean rebuild did not produce release.json' }
    if (-not (Test-Path -LiteralPath $rebuiltDeployPath -PathType Leaf)) { throw 'Clean rebuild did not produce deploy-receipt.json' }
    $rebuiltRelease = Get-Content -LiteralPath $rebuiltReleasePath -Raw | ConvertFrom-Json
    $rebuiltDeploy = Get-Content -LiteralPath $rebuiltDeployPath -Raw | ConvertFrom-Json
    if ($rebuiltRelease.status -ne 'complete' -or [string]$rebuiltRelease.sourceCommit -cne $provenance.SourceCommit -or
        $rebuiltRelease.deployOk -ne $true -or [int]$rebuiltRelease.smokeExitCode -ne 0) {
        throw 'Clean release receipt does not prove the recorded source/deploy/smoke gate'
    }
    if ($rebuiltDeploy.deployOk -ne $true -or [int]$rebuiltDeploy.smokeExitCode -ne 0 -or
        [string]$rebuiltDeploy.sourceCommit -cne $provenance.SourceCommit) {
        throw 'Clean deploy receipt does not prove the recorded source/deploy/smoke gate'
    }
    $rebuiltCleanBuild = Assert-ReleaseCleanBuildEvidence -Release $rebuiltRelease -EvidenceRoot $sourceTree
    $receipt.rebuiltBuildEvidenceFingerprint = $rebuiltCleanBuild.Fingerprint
    $receipt.buildEvidenceMatch = ([string]$receipt.canonicalBuildEvidenceFingerprint -ceq
        [string]$receipt.rebuiltBuildEvidenceFingerprint)
    if (-not $receipt.buildEvidenceMatch) {
        throw 'Canonical and rebuilt clean-build evidence fingerprints differ'
    }
    $receipt.deployOk = $true
    $receipt.smokeExitCode = 0

    $rebuiltPayload = Get-PayloadManifest -Root (Join-Path $sourceTree 'build\deploy')
    $payloadComparison = Compare-Manifest -Expected $release.payloadManifest -Actual $rebuiltPayload
    $receipt.payloadManifestMatch = $payloadComparison.Match
    $receipt['payloadComparison'] = $payloadComparison
    if (-not $payloadComparison.Match) {
        $expectedExe = @($release.payloadManifest | Where-Object { $_.path -eq 'Whisper.exe' })[0]
        $actualExe = @($rebuiltPayload | Where-Object { $_.path -eq 'Whisper.exe' })[0]
        if ($null -ne $expectedExe -and $null -ne $actualExe) {
            $receipt['payloadExecutableComparison'] = [pscustomobject][ordered]@{
                recorded = $expectedExe
                rebuilt = $actualExe
                peTimestamp = Get-PeTimestampComparison -RecordedPath (Join-Path $RepoRoot 'build\Whisper.exe') `
                    -RebuiltPath (Join-Path $sourceTree 'build\Whisper.exe')
            }
        }
        throw ('Clean payload differs: ' + ($payloadComparison.Differences -join '; '))
    }

    $rebuiltPortablePath = Resolve-TreePath -TreeRoot $sourceTree -RelativePath ([string]$release.artifacts.portable.path)
    $rebuiltSetupPath = Resolve-TreePath -TreeRoot $sourceTree -RelativePath ([string]$release.artifacts.setup.path)
    $portableComparison = New-ArtifactComparison -Recorded $release.artifacts.portable `
        -RecordedFullPath $recordedPortablePath -RebuiltFullPath $rebuiltPortablePath
    $setupComparison = New-ArtifactComparison -Recorded $release.artifacts.setup `
        -RecordedFullPath $recordedSetupPath -RebuiltFullPath $rebuiltSetupPath
    $receipt.artifacts = [pscustomobject][ordered]@{
        portable = $portableComparison
        setup = $setupComparison
    }
    if (-not $portableComparison.hashMatch) { throw 'Clean portable artifact is not byte-identical to the recorded artifact' }
    if (-not $setupComparison.hashMatch) { throw 'Clean installer artifact is not byte-identical to the recorded artifact' }

    $receipt.status = 'complete'
    $receipt.completedUtc = [DateTime]::UtcNow.ToString('yyyy-MM-ddTHH:mm:ssZ')
    Write-JsonAtomic -Path $OutputPath -Value ([pscustomobject]$receipt)
    $evidenceWritten = $true
    Remove-Item -LiteralPath $tempTree -Recurse -Force
    $receipt.temporaryTreeRemoved = $true
    Write-JsonAtomic -Path $OutputPath -Value ([pscustomobject]$receipt)
    Write-Output "PASS: exact-commit rebuild reproduced clean-build evidence, payload, portable artifact, and installer byte-for-byte at $OutputPath"
    exit 0
} catch {
    $message = Protect-ErrorMessage -Message $_.Exception.Message
    $receipt.error = $message
    if (-not $VerifyOnly) {
        try {
            Write-JsonAtomic -Path $OutputPath -Value ([pscustomobject]$receipt)
            $evidenceWritten = $true
        } catch {
            Write-Output ('reproducibility: FAILED to write evidence - ' + (Protect-ErrorMessage -Message $_.Exception.Message))
        }
    }
    Write-Output ('reproducibility: FAILED - ' + $message)
    exit 1
} finally {
    if ($script:NativeStageCleanupFailed -and -not [string]::IsNullOrWhiteSpace($tempTree) -and (Test-Path -LiteralPath $tempTree)) {
        Write-Output ('reproducibility: WARNING - temporary tree retained because process-tree cleanup failed: ' + $tempTree)
    } elseif ($evidenceWritten -and -not [string]::IsNullOrWhiteSpace($tempTree) -and (Test-Path -LiteralPath $tempTree)) {
        try {
            Remove-Item -LiteralPath $tempTree -Recurse -Force
            $receipt.temporaryTreeRemoved = $true
            Write-JsonAtomic -Path $OutputPath -Value ([pscustomobject]$receipt)
        } catch {
            Write-Output ('reproducibility: WARNING - temporary tree cleanup failed: ' + (Protect-ErrorMessage -Message $_.Exception.Message))
        }
    }
}
