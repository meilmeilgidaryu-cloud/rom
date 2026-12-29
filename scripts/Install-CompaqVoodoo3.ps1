[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [ValidateScript({ Test-Path -LiteralPath $_ -PathType Leaf })]
    [string]$RomPath,

    [Parameter(Mandatory = $true)]
    [ValidateScript({ Test-Path -LiteralPath $_ -PathType Container })]
    [string]$86BoxDirectory
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$expectedHash = "D5568E3F22C7C08ED817A46F70EE6BB255EA9D6F9948505592F06243B36E9CDB"
$expectedLength = 65536
$resolvedRom = (Resolve-Path -LiteralPath $RomPath).Path
$bytes = [System.IO.File]::ReadAllBytes($resolvedRom)

if ($bytes.Length -ne $expectedLength) {
    throw "Unexpected ROM length: $($bytes.Length) bytes; expected $expectedLength."
}
if ($bytes[0] -ne 0x55 -or $bytes[1] -ne 0xAA) {
    throw "Invalid option-ROM signature. Expected 55 AA."
}

$declaredLength = [int]$bytes[2] * 512
if ($declaredLength -lt 512 -or $declaredLength -gt $bytes.Length) {
    throw "Invalid option-ROM length field: $declaredLength bytes."
}

$checksum = 0
for ($i = 0; $i -lt $declaredLength; $i++) {
    $checksum = ($checksum + [int]$bytes[$i]) -band 0xFF
}
if ($checksum -ne 0) {
    throw "The first option-ROM image checksum is invalid (sum modulo 256 = $checksum)."
}

$actualHash = (Get-FileHash -LiteralPath $resolvedRom -Algorithm SHA256).Hash
if ($actualHash -ne $expectedHash) {
    throw "ROM SHA-256 mismatch. This installer is pinned to the exact uploaded Compaq BIOS image. Actual: $actualHash"
}

$targetDirectory = Join-Path $86BoxDirectory "roms\video\voodoo"
$targetPath = Join-Path $targetDirectory "V3_3500_AGP_SD_2.15.05_Compaq.rom"
New-Item -ItemType Directory -Path $targetDirectory -Force | Out-Null
Copy-Item -LiteralPath $resolvedRom -Destination $targetPath -Force

$installedHash = (Get-FileHash -LiteralPath $targetPath -Algorithm SHA256).Hash
if ($installedHash -ne $expectedHash) {
    throw "Post-copy verification failed. Installed SHA-256: $installedHash"
}

Write-Host "Compaq Voodoo3 3500 ROM installed and verified." -ForegroundColor Green
Write-Host "ROM file: $targetPath"
Write-Host "Image length declared by ROM header: $declaredLength bytes"
Write-Host "SHA-256: $installedHash"
Write-Host ""
Write-Host "In 86Box, select Video: '3dfx Voodoo3 3500 AGP' and Variant: 'Compaq Voodoo3 3500 TV'."
