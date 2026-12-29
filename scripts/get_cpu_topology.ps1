# SPDX-License-Identifier: Apache-2.0
#requires -Version 5.1
# Return one row per physical core. GROUP_AFFINITY below uses the x64 layout.
if ([IntPtr]::Size -ne 8) { throw 'Use 64-bit PowerShell.' }
if (-not ('PulseBuild.CpuTopology' -as [type])) {
    Add-Type -Namespace PulseBuild -Name CpuTopology -MemberDefinition @"
[System.Runtime.InteropServices.DllImport("kernel32.dll", SetLastError = true)]
public static extern bool GetLogicalProcessorInformationEx(
    int relationship, [Out] byte[] buffer, ref uint size);
"@
}
[uint32]$size = 0
# RelationProcessorCore = 0
[void][PulseBuild.CpuTopology]::GetLogicalProcessorInformationEx(0, $null, [ref]$size)
$bytes = New-Object byte[] $size
if (!$size -or ![PulseBuild.CpuTopology]::GetLogicalProcessorInformationEx(0, $bytes, [ref]$size)) {
    throw 'Cannot read Windows processor topology.'
}
for ($offset = 0; $offset -lt $size; $offset += $length) {
    $length = [BitConverter]::ToUInt32($bytes, $offset + 4)
    if ($length -lt 48 -or $offset + $length -gt $size -or
        [BitConverter]::ToUInt16($bytes, $offset + 30) -ne 1 -or
        [BitConverter]::ToUInt16($bytes, $offset + 40) -ne 0) {
        throw 'Expected one Windows processor group.'
    }
    $mask = [BitConverter]::ToInt64($bytes, $offset + 32)
    [pscustomobject]@{
        EfficiencyClass = $bytes[$offset + 9]
        LogicalCPUs = (0..63 | Where-Object { $mask -band (1L -shl $_) }) -join ','
        Mask = $mask
    }
}
