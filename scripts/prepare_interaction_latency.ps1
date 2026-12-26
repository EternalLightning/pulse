# SPDX-License-Identifier: Apache-2.0
# Run once per data set from the repository root. Refuse to reuse an existing folder.
param([Parameter(Mandatory)][ValidatePattern('^[a-zA-Z0-9_-]+$')][string]$Id)
$ErrorActionPreference = 'Stop'
$root = New-Item -ItemType Directory -Path "bench_data/interaction-$Id"
foreach ($name in 'a','b','large') {
    $folder = New-Item -ItemType Directory -Path (Join-Path $root.FullName $name)
    $count = if ($name -eq 'large') { 100000 } else { 128 }
    for ($i = 0; $i -lt $count; ++$i) {
        $path = [IO.Path]::Combine($folder.FullName, "$name-$i.txt")
        [IO.File]::Open($path, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write).Dispose()
    }
}
Set-Content -LiteralPath (Join-Path $root.FullName 'ready') -Value 'interaction-v1'
