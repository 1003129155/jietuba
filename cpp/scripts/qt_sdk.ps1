# The Qt version the SDKs are built at, and where each SDK lives. Dot-source it: the scripts and the
# workflows take both from here, so a Qt upgrade changes this one line.
$QtVersion = '6.12.1'

# <SdkDir>\<version>\msvc2022_64 (shared), msvc2022_64_static or msvc2022_arm64_static; .sdk beside the
# scripts when SdkDir is not given.
function Get-QtSdkRoot([switch]$Static, [ValidateSet('x64', 'arm64')][string]$Arch = 'x64', [string]$SdkDir = '', [string]$Version = $QtVersion) {
    if (-not $SdkDir) { $SdkDir = Join-Path (Split-Path $PSScriptRoot -Parent) '.sdk' }
    $name = if ($Arch -eq 'arm64') { 'msvc2022_arm64_static' } elseif ($Static) { 'msvc2022_64_static' } else { 'msvc2022_64' }
    Join-Path (Join-Path $SdkDir $Version) $name
}
