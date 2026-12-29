# SPDX-License-Identifier: GPL-3.0-only
# Installs the WinUSB test package for the OP-COM cable. Run from an elevated PowerShell after make-catalog.ps1.
# It trusts the self-signed test certificate (Root and TrustedPublisher, machine-wide), adds the package with
# pnputil, and restarts the cable so Windows rebinds it. Undo with uninstall-test.ps1.
param(
    [string]$OutDir = (Join-Path $PSScriptRoot "build")
)

$ErrorActionPreference = "Stop"
$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw "Run this from an elevated PowerShell (Run as administrator)."
}

$OutDir = (Resolve-Path $OutDir).Path
$cer = Join-Path $OutDir "opcom-winusb-test.cer"
$inf = Join-Path $OutDir "opcom-winusb.inf"
if (-not (Test-Path $cer) -or -not (Test-Path (Join-Path $OutDir "opcom-winusb.cat"))) {
    throw "Missing $cer or the catalog; run make-catalog.ps1 first."
}

Import-Certificate -FilePath $cer -CertStoreLocation Cert:\LocalMachine\Root | Out-Null
Import-Certificate -FilePath $cer -CertStoreLocation Cert:\LocalMachine\TrustedPublisher | Out-Null

pnputil /add-driver $inf /install
# 259 (ERROR_NO_MORE_ITEMS) means the package is already in the driver store and up to date on the device.
if ($LASTEXITCODE -notin 0, 259) { throw "pnputil /add-driver failed with exit code $LASTEXITCODE" }

$cable = Get-PnpDevice | Where-Object { $_.InstanceId -match 'VID_0403&PID_4F50' -and $_.Present } | Select-Object -First 1
if (-not $cable) { throw "The OP-COM cable is not connected; plug it in and run this script again." }
pnputil /restart-device $cable.InstanceId
Start-Sleep -Seconds 3

Get-PnpDevice -InstanceId $cable.InstanceId | Select-Object Status, FriendlyName, InstanceId, Service | Format-List | Out-String -Width 200
