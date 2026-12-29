# SPDX-License-Identifier: GPL-3.0-only
# Removes the WinUSB test package and the test certificate, then restarts the cable so FTDIBUS binds again
# (the D2XX and COM-port path). Run from an elevated PowerShell.
$ErrorActionPreference = "Stop"
$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw "Run this from an elevated PowerShell (Run as administrator)."
}

# pnputil prints one block per driver package, separated by blank lines. The Original Name line can come
# before or after the Published Name line, so match on the whole block.
$names = @()
$block = @()
foreach ($line in (pnputil /enum-drivers) + "") {
    if ($line.Trim() -ne "") {
        $block += $line
        continue
    }
    $text = $block -join "`n"
    if ($text -match 'Original Name:\s*opcom-winusb\.inf' -and $text -match 'Published Name:\s*(oem\d+\.inf)') {
        $names += $Matches[1]
    }
    $block = @()
}
foreach ($name in $names) {
    pnputil /delete-driver $name /uninstall /force
}

$cable = Get-PnpDevice | Where-Object { $_.InstanceId -match 'VID_0403&PID_4F50' -and $_.Present } | Select-Object -First 1
if ($cable) {
    pnputil /restart-device $cable.InstanceId
}

Get-ChildItem Cert:\LocalMachine\Root, Cert:\LocalMachine\TrustedPublisher |
    Where-Object { $_.Subject -eq "CN=OpenDIAG WinUSB test (self-signed)" } | Remove-Item

Write-Output "REMOVED_PACKAGES $($names -join ', ')"
if ($cable) { Get-PnpDevice -InstanceId $cable.InstanceId | Select-Object Status, FriendlyName, Service | Format-List | Out-String -Width 200 }
