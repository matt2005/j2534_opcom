# SPDX-License-Identifier: GPL-3.0-only
# Makes the catalog for opcom-winusb.inf and signs it with a self-signed test certificate.
# Needs no administrator rights. Install-test.ps1 trusts the certificate and installs the package.
# Output goes to the build folder next to this script (generated, not committed).
param(
    [string]$OutDir = (Join-Path $PSScriptRoot "build"),
    [string]$Subject = "CN=OpenDIAG WinUSB test (self-signed)"
)

$ErrorActionPreference = "Stop"
$inf = Join-Path $PSScriptRoot "opcom-winusb.inf"
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$OutDir = (Resolve-Path $OutDir).Path

# Reuse the test certificate if it exists; it lives in the current user's store.
$cert = Get-ChildItem Cert:\CurrentUser\My | Where-Object { $_.Subject -eq $Subject -and $_.HasPrivateKey } | Select-Object -First 1
if (-not $cert) {
    $cert = New-SelfSignedCertificate -Type CodeSigningCert -Subject $Subject -KeyAlgorithm RSA -KeyLength 2048 `
        -HashAlgorithm SHA256 -CertStoreLocation Cert:\CurrentUser\My -NotAfter (Get-Date).AddYears(2)
}
Export-Certificate -Cert $cert -FilePath (Join-Path $OutDir "opcom-winusb-test.cer") | Out-Null

$kits = Get-ChildItem "C:\Program Files (x86)\Windows Kits\10\bin" -Directory | Sort-Object Name -Descending
$bin = $kits | ForEach-Object { Join-Path $_.FullName "x64" } | Where-Object { Test-Path (Join-Path $_ "makecat.exe") } | Select-Object -First 1
if (-not $bin) { throw "makecat.exe not found under Windows Kits; install the Windows SDK" }
$makecat = Join-Path $bin "makecat.exe"
$signtool = Join-Path $bin "signtool.exe"

Copy-Item $inf (Join-Path $OutDir "opcom-winusb.inf") -Force
$cdf = Join-Path $OutDir "opcom-winusb.cdf"
@"
[CatalogHeader]
Name=opcom-winusb.cat
ResultDir=$OutDir
PublicVersion=0x0000001
EncodingType=0x00010001
CatalogVersion=2
HashAlgorithms=SHA256

[CatalogFiles]
<HASH>opcom-winusb.inf=$(Join-Path $OutDir "opcom-winusb.inf")
"@ | Set-Content -Path $cdf -Encoding ASCII

& $makecat -v $cdf
if ($LASTEXITCODE -ne 0) { throw "makecat failed with exit code $LASTEXITCODE" }

$catalog = Join-Path $OutDir "opcom-winusb.cat"
& $signtool sign /v /fd SHA256 /sha1 $cert.Thumbprint $catalog
if ($LASTEXITCODE -ne 0) { throw "signtool failed with exit code $LASTEXITCODE" }

Write-Output "CATALOG $catalog"
Write-Output "CERT_THUMBPRINT $($cert.Thumbprint)"
Write-Output "CERT_FILE $(Join-Path $OutDir 'opcom-winusb-test.cer')"
