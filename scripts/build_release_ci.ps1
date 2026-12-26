# SPDX-License-Identifier: Apache-2.0
# Pulse project; see LICENSE and NOTICE for licensing and attribution.
# Modified by EternalLightning for this independent distribution, including licensing notices.
# Existing third-party notices and license terms remain applicable.

#requires -Version 7.2
param(
    [string]$BuildDir = 'build-ci'
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
Set-Location $repo
$build = [IO.Path]::GetFullPath((Join-Path $repo $BuildDir))
if (-not $build.StartsWith($repo + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
    throw 'BuildDir must be inside the repository'
}
# The release tag pins the complete SDK; CI verifies it before configuring CMake.
$sdkRoot = & (Join-Path $PSScriptRoot 'verify_lumatext_sdk.ps1')
New-Item -ItemType Directory -Path $build -Force | Out-Null
'[SKIPPED] Actual installation requires an isolated Windows installation host' |
    Set-Content -LiteralPath "$build\delivery.log"
# Release verification is scoped to the changes being shipped. pulse already
# depends on all five packaged helpers; standalone tests need explicit targets.
$testNames = @('pulse_rename_ops_test', 'pulse_child_edit_test', 'pulse_localization_test',
    'pulse_app_controllers_test',
    'pulse_change_tracking_polling_test', 'pulse_change_tracking_test',
    'pulse_change_tracking_memory_test', 'pulse_change_feed_memory_test', 'pulse_usn_packet_queue_test',
    'pulse_content_progress_ui_test', 'pulse_operation_presentation_test', 'pulse_column_strip_test')
$testTargets = (@('pulse', 'pulse_index_engine_test', 'pulse_index_host_stress',
    'pulse_preview_test', 'pulse_preview_handler_probe', 'pulse_playback_controls_test') + $testNames)
$toolchainArgs = @('-DPULSE_BUILD_PROGRESS_UI_TESTS=ON', '-DPULSE_WITH_LUMATEXT=ON',
    '-DLUMATEXT_SOURCE_DIR=', "-DCMAKE_PREFIX_PATH=$sdkRoot")
& (Join-Path $PSScriptRoot 'build.ps1') -BuildDir $BuildDir -Configure -EnableSelfTests -ArchitectureFixtures -Targets $testTargets -CMakeArgs $toolchainArgs
& (Join-Path $PSScriptRoot 'verify_core.ps1') -BuildDir $BuildDir -Release
foreach ($testName in $testNames) {
    & (Join-Path $build "$testName.exe")
    if ($LASTEXITCODE -ne 0) { throw "$testName failed" }
}
& (Join-Path $build 'pulse_playback_controls_test.exe') --timeline-only
if ($LASTEXITCODE -ne 0) { throw 'Playback timeline regression failed' }
& (Join-Path $build 'pulse_preview_test.exe') --vector-only
if ($LASTEXITCODE -ne 0) { throw 'Vector preview regression failed' }
& (Join-Path $build 'pulse_preview_handler_probe.exe') --cooldown-test
if ($LASTEXITCODE -ne 0) { throw 'Preview provider cooldown regression failed' }
foreach ($mode in @('--startup-stop', '--shell-roundtrip')) {
    & (Join-Path $build 'pulse_rename_ops_test.exe') $mode
    if ($LASTEXITCODE -ne 0) { throw "Rename lifecycle check $mode failed" }
}
$env:PULSE_SELFTEST_NO_SCREENSHOTS = '1'
foreach ($mode in @('--parent-cycle-only', '--quiet-maintenance-only', '--name-pool-only',
    '--maintenance-only', '--usn-only', '--feed-only', '--folder-sizes-only')) {
    & (Join-Path $build 'pulse_index_engine_test.exe') $mode
    if ($LASTEXITCODE -ne 0) { throw "Index regression $mode failed" }
}
& (Join-Path $build 'pulse_app_controllers_test.exe') --layout-search-prefs
if ($LASTEXITCODE -ne 0) { throw 'Panel layout/preferences regression failed' }
& (Join-Path $build 'pulse_change_feed_memory_test.exe') --probe
if ($LASTEXITCODE -ne 0) { throw 'Opt-in memory probe regression failed' }
foreach ($mode in @('--service-start-only', '--shutdown-only', '--live-dedup-only', '--folder-sizes-only')) {
    & (Join-Path $build 'pulse_index_host_stress.exe') $mode
    if ($LASTEXITCODE -ne 0) { throw "Index lifecycle check $mode failed" }
}
$selftestCases = @('rename-editor', 'rename-editor-native', 'operation-toast',
    'filter-controls', 'rename-outside', 'address-editor', 'address-editor-native', 'release-panels-hidden', 'pr-shell', 'pin-reorder', 'snapshot-patch', 'list-columns',
    'filename-render', 'filename-render-native', 'folder-views', 'pane-header-icons', 'folder-sizes', 'tray-stack')
$selftestLogs = @{
    'folder-sizes' = 'bench_data/folder-sizes/results.log'
    'pane-header-icons' = 'bench_data/pane-header-icons/results.log'
    'filename-render' = 'bench_data/filename-render/results.log'
    'filename-render-native' = 'bench_data/filename-render/results.log'
    'rename-editor' = 'bench_data/rename-editor/results.log'
    'rename-editor-native' = 'bench_data/rename-editor/results.log'
    'operation-toast' = 'bench_data/operation-toast/results.log'
    'address-editor' = 'bench_data/address-editor/results.log'
    'address-editor-native' = 'bench_data/address-editor/results.log'
}
foreach ($testCase in $selftestCases) {
    $env:PULSE_SELFTEST_CASE = $testCase -replace '-native$', ''
    $env:PULSE_LUMATEXT = if ($testCase.EndsWith('-native')) { '0' } else { '1' }
    $selftest = Start-Process -FilePath (Join-Path $build 'Pulse.exe') -ArgumentList '--selftest' -WindowStyle Hidden -PassThru
    $finished = $selftest.WaitForExit(120000)
    if (-not $finished) { $selftest.Kill(); $selftest.WaitForExit() }
    $selftest.Refresh()
    $caseLog = Join-Path $build "selftest-$testCase.log"
    $sourceLog = if ($selftestLogs.ContainsKey($testCase)) { $selftestLogs[$testCase] } else { 'bench_data/selftest_1b2_last.log' }
    Copy-Item $sourceLog $caseLog -ErrorAction SilentlyContinue
    if (-not $finished) { throw "Selftest $testCase timed out" }
    if ($selftest.ExitCode -ne 0) {
        Get-Content $caseLog -ErrorAction SilentlyContinue | Select-String '\[FAIL\]'
        throw "Selftest $testCase failed: $($selftest.ExitCode)"
    }
}
Remove-Item Env:PULSE_SELFTEST_CASE
$liveLog = Join-Path $build 'content-live-selection.log'
$env:PULSE_TEST_SEARCH_FLOW = $liveLog
$env:PULSE_TEST_CONTENT_LIVE_SELECTION = '1'
$live = Start-Process -FilePath (Join-Path $build 'Pulse.exe') -ArgumentList '--test-instance', '--shot',
    (Join-Path $build 'content-live-selection.png'), $env:TEMP -WindowStyle Hidden -PassThru
$liveDone = $live.WaitForExit(60000)
if (-not $liveDone) { $live.Kill(); $live.WaitForExit() }
$live.Refresh()
Remove-Item Env:PULSE_TEST_SEARCH_FLOW, Env:PULSE_TEST_CONTENT_LIVE_SELECTION
if (-not $liveDone -or $live.ExitCode -ne 0) {
    Get-Content $liveLog -ErrorAction SilentlyContinue
    throw 'Live content selection regression failed'
}
Remove-Item Env:PULSE_LUMATEXT
function Invoke-DeliveryStage([string]$Name, [scriptblock]$Action) {
    Write-Host "[RUN] $Name"
    $status = 'FAILED'
    try {
        & $Action
        $status = 'PASSED'
    } finally {
        "[$status] $Name" | Tee-Object -FilePath "$build\delivery.log" -Append
    }
}
Invoke-DeliveryStage 'Production build and payload checks' {
    # Strip both embedded tests and architecture fixtures from the delivery configuration.
    & (Join-Path $PSScriptRoot 'build.ps1') -BuildDir $BuildDir -Configure -Targets pulse -CMakeArgs $toolchainArgs
    & (Join-Path $repo 'scripts/check_release_payload.ps1') -BuildDir $build
    $licenses = Join-Path $build 'licenses/LumaText'
    New-Item -ItemType Directory -Path $licenses -Force | Out-Null
    Copy-Item -Path (Join-Path $sdkRoot 'share/LumaText/licenses/*') -Destination $licenses
}
Invoke-DeliveryStage 'Installer compilation' {
    $iscc = @("${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe", "$env:ProgramFiles\Inno Setup 6\ISCC.exe",
        "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe") | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
    if (-not $iscc) { throw 'Inno Setup 6 is required' }
    $version = (Get-Content version.txt -Raw).Trim()
    $arguments = @("/DAppVersion=$version", "/DBuildDir=$build")
    & $iscc @arguments installer/PulseSetup.iss
    if ($LASTEXITCODE -ne 0) { throw 'Installer compilation failed' }
}
