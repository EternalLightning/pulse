# SPDX-License-Identifier: Apache-2.0
# Pulse project; see LICENSE and NOTICE for licensing and attribution.
# Modified by EternalLightning for this independent distribution, including licensing notices.
# Existing third-party notices and license terms remain applicable.

#requires -Version 5.1
[CmdletBinding()]
param(
    [string]$BuildDir = 'build-release',
    [string]$SourceDir = '.',
    [string[]]$Targets = @('pulse'),
    [switch]$Configure,
    [switch]$EnsureConfiguration,
    [switch]$Clean,
    [switch]$EnableSelfTests,
    [switch]$ArchitectureFixtures,
    [ValidateRange(1,64)][int]$Parallel = 8,
    [string[]]$CMakeArgs = @(),
    [switch]$NoAffinity
)
$ErrorActionPreference = 'Stop'
$env:PSModulePath = (Join-Path $PSHOME 'Modules') + [IO.Path]::PathSeparator + $env:PSModulePath
$repo = Split-Path -Parent $PSScriptRoot
Set-Location -LiteralPath $repo
$build = [IO.Path]::GetFullPath((Join-Path $repo $BuildDir))
if (!$build.StartsWith($repo + '\', [StringComparison]::OrdinalIgnoreCase)) { throw 'BuildDir must be inside this repository' }
$relative = $build.Substring($repo.Length + 1)
if ($relative -notmatch '^(build[^\\]*|out)(\\|$)') { throw 'Use a build* directory or a directory under out' }
$source = [IO.Path]::GetFullPath((Join-Path $repo $SourceDir))
if ($source -ne $repo -and !$source.StartsWith($repo + '\', [StringComparison]::OrdinalIgnoreCase)) { throw 'SourceDir must be inside this repository' }
for ($item = $build; $item.Length -gt $repo.Length; $item = Split-Path -Parent $item) {
    if ((Test-Path -LiteralPath $item) -and ((Get-Item -LiteralPath $item -Force).Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw 'BuildDir must not traverse reparse points'
    }
}
& (Join-Path $PSScriptRoot 'setup_build_tools.ps1') -Quiet
$tools = Get-Content -LiteralPath (Join-Path $repo '.build-tools\paths.json') -Raw -Encoding UTF8 | ConvertFrom-Json
$locks = Join-Path $repo '.build-tools\locks'
New-Item -ItemType Directory -Path $locks -Force | Out-Null
$hasher = [Security.Cryptography.SHA256]::Create()
try { $key = ([BitConverter]::ToString($hasher.ComputeHash([Text.Encoding]::UTF8.GetBytes($build.ToUpperInvariant())))).Replace('-', '') }
finally { $hasher.Dispose() }
$gate = $null
$restoreAffinity = $null
try {
    try { $gate = [IO.File]::Open((Join-Path $locks "$key.lock"), 'OpenOrCreate', 'ReadWrite', 'None') }
    catch {
        if (($_.Exception.GetBaseException().HResult -band 65535) -notin @(32,33)) { throw }
        throw "Another build owns $build. Use a different build directory or wait for it to finish."
    }
    $environment = & cmd.exe /d /c "call `"$PSScriptRoot\vcvars.bat`" >nul && set"
    if ($LASTEXITCODE -ne 0) { throw 'Cannot initialize the x64 compiler environment' }
    foreach ($line in $environment) {
        $separator = $line.IndexOf('=')
        if ($separator -gt 0) { [Environment]::SetEnvironmentVariable($line.Substring(0,$separator), $line.Substring($separator+1), 'Process') }
    }
    foreach ($name in @('CL', '_CL_', 'LINK', '_LINK_')) { [Environment]::SetEnvironmentVariable($name, $null, 'Process') }
    if ($Clean -and (Test-Path -LiteralPath $build)) {
        # The absolute target, its workspace boundary and reparse parents were checked above.
        Remove-Item -LiteralPath $build -Recurse -Force
    }
    New-Item -ItemType Directory -Path $build -Force | Out-Null
    $cache = Join-Path $build 'CMakeCache.txt'
    $settings = [ordered]@{
        CMAKE_BUILD_TYPE = 'Release'
        CMAKE_MSVC_RUNTIME_LIBRARY = 'MultiThreaded'
        PULSE_WITH_SELFTEST = if ($EnableSelfTests) { 'ON' } else { 'OFF' }
        PULSE_BUILD_ARCHITECTURE_FIXTURES = if ($ArchitectureFixtures) { 'ON' } else { 'OFF' }
    }
    $needsConfigure = $Configure -or $Clean -or !(Test-Path -LiteralPath $cache)
    if (!$needsConfigure) {
        $cacheText = Get-Content -LiteralPath $cache -Raw
        $cachedCmake = [regex]::Match($cacheText, '(?m)^CMAKE_COMMAND:INTERNAL=(.+)$').Groups[1].Value.Trim().Replace('/','\')
        $cachedNinja = [regex]::Match($cacheText, '(?m)^CMAKE_MAKE_PROGRAM:[^=]+=(.+)$').Groups[1].Value.Trim().Replace('/','\')
        $cachedSource = [regex]::Match($cacheText, '(?m)^CMAKE_HOME_DIRECTORY:INTERNAL=(.+)$').Groups[1].Value.Trim().Replace('/','\')
        if ($cachedSource -ne $source) { throw 'This build directory belongs to another source tree. Use its SourceDir or a different BuildDir.' }
        $toolchainChanged = $cachedCmake -ne $tools.cmake -or $cachedNinja -ne $tools.ninja
        if ($EnsureConfiguration) {
            $needsConfigure = $toolchainChanged -or $CMakeArgs.Count -gt 0 -or
                $cacheText -cnotmatch '(?m)^CMAKE_GENERATOR:INTERNAL=Ninja\r?$' -or
                !(Test-Path -LiteralPath (Join-Path $build 'build.ninja') -PathType Leaf)
            foreach ($setting in $settings.GetEnumerator()) {
                $expected = [regex]::Escape($setting.Value)
                if ($cacheText -cnotmatch "(?m)^$($setting.Key):[^=\r\n]+=$expected\r?$") {
                    $needsConfigure = $true
                    break
                }
            }
        } elseif ($toolchainChanged) {
            throw 'This cache uses another toolchain. Reconfigure with -Configure, or use -Clean for a damaged cache.'
        }
    }
    if (!$NoAffinity) {
        try {
            $cores = @( & (Join-Path $PSScriptRoot 'get_cpu_topology.ps1') )
            $classes = @($cores.EfficiencyClass | Sort-Object -Unique)
            if ($classes.Count -gt 1) {
                $mask = 0L
                foreach ($core in $cores) {
                    if ($core.EfficiencyClass -eq $classes[-1]) { $mask = $mask -bor $core.Mask }
                }
                $hostProcess = [Diagnostics.Process]::GetCurrentProcess()
                $original = $hostProcess.ProcessorAffinity
                $mask = $mask -band $original.ToInt64()
                if (!$mask) { throw 'No performance cores in the current affinity mask.' }
                $restoreAffinity = $original
                $hostProcess.ProcessorAffinity = [IntPtr]$mask
                Write-Host ('Build P-core affinity: 0x{0:X} (parallel {1})' -f $mask, $Parallel)
            }
        } catch {
            Write-Warning "P-core affinity unavailable: $_"
        }
    }
    if ($needsConfigure) {
        $config = @('-S', $source, '-B', $build, '-G', 'Ninja', "-DCMAKE_MAKE_PROGRAM=$($tools.ninja)")
        $definitions = @($settings.GetEnumerator() | ForEach-Object { "-D$($_.Key)=$($_.Value)" })
        & $tools.cmake @config @definitions @CMakeArgs
        if ($LASTEXITCODE -ne 0) { throw 'CMake configure failed' }
    } elseif ($EnsureConfiguration) {
        Write-Host "Reusing CMake configuration: $build"
    }
    if ((Test-Path -LiteralPath (Join-Path $build '.ninja_deps') -PathType Leaf) -and
        (Test-Path -LiteralPath (Join-Path $build 'build.ninja') -PathType Leaf)) {
        # A duplicate path ID can survive Ninja's truncation and hide all
        # subsequent writes. Recompact under the build lock before appending.
        $savedPreference = $ErrorActionPreference
        try {
            $ErrorActionPreference = 'Continue'
            $probe = & $tools.ninja -C $build -t deps build.ninja 2>&1
            if ($LASTEXITCODE -ne 0) { throw "Ninja dependency check failed: $probe" }
            if ("$probe" -match 'premature end of file; recovering') {
                Write-Warning 'Recompacting damaged Ninja dependency log'
                & $tools.ninja -C $build -t recompact
                if ($LASTEXITCODE -ne 0) { throw 'Ninja log recompaction failed' }
            }
        } finally { $ErrorActionPreference = $savedPreference }
    }
    & $tools.cmake --build $build --parallel $Parallel --target @Targets
    if ($LASTEXITCODE -ne 0) { throw 'Build failed' }
} finally {
    if ($gate) { $gate.Dispose() }
    if ($null -ne $restoreAffinity) { $hostProcess.ProcessorAffinity = $restoreAffinity }
}
