# SPDX-License-Identifier: GPL-3.0-only
# Makes a copy of the original OP-COM program folder in which its D2XX libraries are replaced by the
# logging shim (ftd2xx_capture.dll). The source folder is only read. In the copy, ftd2xx.dll and
# opcomusb.dll (a renamed ftd2xx.dll) become the shim, and the real libraries stay beside them as
# ftd2xx_real.dll and opcomusb_real.dll. Run OP-COM.exe from the copy; the capture is written to
# ftdi-capture.log in that folder.
param(
    [Parameter(Mandatory = $true)][string]$Source,
    [Parameter(Mandatory = $true)][string]$Destination,
    [string]$Shim = (Join-Path $PSScriptRoot '..\..\build\docker\ftd2xx_capture.dll')
)
$ErrorActionPreference = 'Stop'

foreach ($required in @($Source, $Shim, (Join-Path $Source 'OP-COM.exe'), (Join-Path $Source 'ftd2xx.dll'), (Join-Path $Source 'opcomusb.dll'))) {
    if (-not (Test-Path -LiteralPath $required)) { throw "Missing: $required" }
}
if (Test-Path -LiteralPath $Destination) { throw "Destination already exists, not touching it: $Destination" }

Copy-Item -LiteralPath $Source -Destination $Destination -Recurse
foreach ($name in 'ftd2xx', 'opcomusb') {
    Rename-Item -LiteralPath (Join-Path $Destination "$name.dll") -NewName "${name}_real.dll"
    Copy-Item -LiteralPath $Shim -Destination (Join-Path $Destination "$name.dll")
}
Write-Host "Capture copy ready: $Destination"
Write-Host "Run $(Join-Path $Destination 'OP-COM.exe'); the log is $(Join-Path $Destination 'ftdi-capture.log')"
