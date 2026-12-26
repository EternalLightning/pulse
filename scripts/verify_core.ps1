# SPDX-License-Identifier: Apache-2.0
#requires -Version 7.2
[CmdletBinding(DefaultParameterSetName = 'Selected')]
param(
    [string]$BuildDir = 'build-dev',
    [Parameter(Mandatory, ParameterSetName = 'Selected')]
    [ValidateSet('vertical-tabs','multi-sort','photos','compare','scheduler','duplicates','recycle')]
    [string[]]$Cases,
    [Parameter(Mandatory, ParameterSetName = 'Release')]
    [switch]$Release,
    [switch]$StageBinaries,
    [ValidateRange(1,64)][int]$Parallel = 4
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$build = [IO.Path]::GetFullPath((Join-Path $repo $BuildDir))
if (!$build.StartsWith($repo + '\', [StringComparison]::OrdinalIgnoreCase) -or
    $build.Substring($repo.Length + 1) -notmatch '^(build[^\\]*|out)(\\|$)') {
    throw 'Use a repository build directory'
}
for ($dir = $build; $dir.Length -gt $repo.Length; $dir = Split-Path -Parent $dir) {
    if ((Get-Item -LiteralPath $dir).Attributes -band [IO.FileAttributes]::ReparsePoint) {
        throw "Unexpected reparse point: $dir"
    }
}
$definitions = [ordered]@{
    'vertical-tabs' = @('pulse_titlebar_layout_test', '--vertical-tabs')
    'multi-sort'    = @('pulse_multi_sort_test')
    'photos'        = @('pulse_photo_view_test')
    'compare'       = @('pulse_feature_sync_application_test', '--compare-only')
    'scheduler'     = @('pulse_ops_test', '--filter', 'scheduler')
    'duplicates'    = @('pulse_duplicate_scan_test')
    'recycle'       = @('pulse_duplicate_recycle_test')
}
# The recycle fixture exercises the real Shell recycle bin and is opt-in.
if ($Release) { $Cases = @($definitions.Keys | Where-Object { $_ -ne 'recycle' }) }
if (!$Cases) { throw 'Select at least one case or use -Release' }
$output = Join-Path $build 'core-checks'
if ((Test-Path -LiteralPath $output) -and
    ((Get-Item -LiteralPath $output).Attributes -band [IO.FileAttributes]::ReparsePoint)) {
    throw 'Unexpected reparse point in report path'
}
New-Item -ItemType Directory -Force -Path $output | Out-Null
$integrity = [regex]::Match((whoami.exe /groups /fo csv /nh | Out-String), 'S-1-16-\d+').Value
$peer = $env:PULSE_TEST_SCHEDULER_PEER
# vcvars routes TEMP/TMP to the build volume. Keep staged fixtures on the
# caller's volume so a requested peer does not accidentally become local.
$stageRoot = [IO.Path]::GetTempPath()
$checks = foreach ($name in $definitions.Keys) {
    $selected = $Cases -contains $name
    [pscustomobject]@{
        name = $name
        target = $definitions[$name][0]
        arguments = @($definitions[$name] | Select-Object -Skip 1)
        build = if ($selected) { 'pending' } else { 'skipped' }
        execution = 'skipped'
        reason = if ($selected) { 'not reached' } elseif ($name -eq 'recycle') { 'requires an isolated medium-integrity Shell run' } else { 'not selected' }
        exitCode = $null
        log = $null
        passedChecks = 0
    }
}
$report = [ordered]@{
    started = [DateTimeOffset]::Now.ToString('o')
    os = [Environment]::OSVersion.VersionString
    integrity = $integrity
    staged = [bool]$StageBinaries
    testVolume = [IO.Path]::GetPathRoot($(if ($StageBinaries) { $stageRoot } else { $build }))
    peerVolume = if ($peer) { [IO.Path]::GetPathRoot([IO.Path]::GetFullPath($peer)) }
    checks = $checks
    crossVolume = if ($Cases -notcontains 'scheduler') { 'skipped: scheduler not selected' }
        elseif (!$peer) { 'skipped: PULSE_TEST_SCHEDULER_PEER not set' } else { 'pending' }
    mobileDevice = 'skipped: requires a connected test device and isolated destination'
    cloudDownload = 'skipped: requires an isolated online-only provider fixture'
}
function Write-CoreReport {
    $report | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $output 'results.json') -Encoding utf8
}

$selectedChecks = @($checks | Where-Object { $_.build -eq 'pending' })
$runDir = $build
$copies = @()
Push-Location -LiteralPath $repo
try {
    Write-CoreReport
    try {
        if ($Cases -contains 'vertical-tabs' -and
            !(Select-String -LiteralPath "$build\CMakeCache.txt" -Pattern '^PULSE_BUILD_ARCHITECTURE_FIXTURES:BOOL=ON$' -Quiet)) {
            throw 'Configure this build with -ArchitectureFixtures before running vertical-tabs'
        }
        & "$PSScriptRoot\build.ps1" -BuildDir $BuildDir -Targets $selectedChecks.target -Parallel $Parallel |
            Tee-Object -FilePath "$output\build.log"
        foreach ($check in $selectedChecks) {
            if (!(Test-Path -LiteralPath "$build\$($check.target).exe" -PathType Leaf)) { throw "Missing $($check.target)" }
            $check.build = 'built'
            Write-Host "[BUILT] $($check.target)"
        }
    } catch {
        foreach ($check in $selectedChecks) {
            if ($check.build -eq 'pending') { $check.build = 'failed'; $check.reason = $_.Exception.Message }
        }
        throw
    }
    if (($StageBinaries -or $Cases -contains 'recycle') -and $integrity -ne 'S-1-16-8192') {
        throw 'Staging and real recycling require a medium-integrity PowerShell session'
    }
    if ($StageBinaries) {
        $runDir = Join-Path $stageRoot ('PulseCore-' + [guid]::NewGuid().ToString('N'))
        New-Item -ItemType Directory -Path $runDir | Out-Null
        $files = @($selectedChecks | ForEach-Object { $_.target + '.exe' })
        if ($Cases -contains 'scheduler' -or $Cases -contains 'recycle' -or $Cases -contains 'compare') { $files += 'Pulse.Shell.exe' }
        if ($Cases -contains 'recycle') { $files += 'Pulse.Index.exe' }
        if ($Cases -contains 'photos') { $files += 'Pulse.Preview.exe' }
        foreach ($dll in 'lumatext.dll','pdfium.dll') {
            if (Test-Path -LiteralPath "$build\$dll") { $files += $dll }
        }
        foreach ($file in $files) {
            $source = Join-Path $build $file
            $copy = Join-Path $runDir $file
            $copies += $copy
            [IO.File]::WriteAllBytes($copy, [IO.File]::ReadAllBytes($source))
            if ((Get-FileHash -LiteralPath $source).Hash -ne (Get-FileHash -LiteralPath $copy).Hash) {
                throw "Staged file mismatch: $file"
            }
        }
        Write-Host "[STAGED] $($copies.Count) matching SHA-256 hashes, $integrity"
    }
    foreach ($check in $selectedChecks) {
        $check.log = $check.name + '.log'
        $log = Join-Path $output $check.log
        $arguments = $check.arguments
        $check.execution = 'running'
        $check.reason = ''
        Write-CoreReport
        Write-Host "[RUN] $($check.target) $arguments"
        try {
            & "$runDir\$($check.target).exe" @arguments 2>&1 | Tee-Object -FilePath $log
            $check.exitCode = $LASTEXITCODE
            $check.passedChecks = @(Select-String -LiteralPath $log -Pattern '^\[PASS\]').Count
            if ($check.exitCode -ne 0) { throw "$($check.name) exited with $($check.exitCode)" }
            if (!$check.passedChecks -or (Select-String -LiteralPath $log -Pattern '^\[(FAIL|SKIP|BLOCKED)\]' -Quiet)) {
                throw "$($check.name) did not complete all mandatory checks"
            }
            if ($check.name -eq 'scheduler' -and $peer) {
                if (!(Select-String -LiteralPath $log -SimpleMatch '[PASS] second volume copy completes' -Quiet)) {
                    throw 'Requested cross-volume check did not execute'
                }
                $report.crossVolume = 'passed'
            }
            $check.execution = 'passed'
        } catch {
            $check.execution = 'failed'
            $check.reason = $_.Exception.Message
            if ($check.name -eq 'scheduler' -and $peer) { $report.crossVolume = 'failed' }
            throw
        }
    }
} catch {
    $report.failure = $_.Exception.Message
    throw
} finally {
    Pop-Location
    if ($report.crossVolume -eq 'pending') { $report.crossVolume = 'skipped: scheduler not reached' }
    Write-CoreReport
    foreach ($check in $checks) {
        Write-Host "[$($check.execution.ToUpperInvariant())] $($check.name) $($check.reason)"
    }
    Write-Host "Cross-volume scheduler: $($report.crossVolume)"
    Write-Host "Mobile device: $($report.mobileDevice)"
    Write-Host "Cloud download: $($report.cloudDownload)"
    if ($runDir -ne $build) {
        foreach ($copy in $copies) { [IO.File]::Delete($copy) }
        [IO.Directory]::Delete($runDir)
    }
}
