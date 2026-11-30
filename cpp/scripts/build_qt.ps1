param(
    [ValidateSet('x64', 'arm64')][string]$Arch = 'x64',
    # The static SDK of the single-file build (build.ps1 -Static) instead of the shared one.
    [switch]$Static,
    # The shared SDK with the debug libraries as well, for build.ps1 -Configuration Debug.
    [switch]$WithDebug,
    # Where the SDKs, sources and build trees go; .sdk beside the scripts by default.
    [string]$SdkDir = ''
)
# Builds qtbase, qtsvg and qtimageformats from the official sources with the changes in qt_patches applied:
# shared into <SdkDir>\<version>\msvc2022_64, the SDK of the default build, or with -Static into
# msvc2022_64_static (or msvc2022_arm64_static) for the single-file build. On an existing SDK only the modules
# it lacks (no SBOM of theirs) are built. ARM64 is static only, cross-compiled on x64 with the tools of the x64
# static build, so build that first.
$ErrorActionPreference = 'Stop'
$env:VSLANG = '1033'
. (Join-Path $PSScriptRoot 'qt_sdk.ps1')
$Version = $QtVersion
if ($Arch -eq 'arm64' -and -not $Static) { throw 'ARM64 is built only as the static SDK: add -Static.' }
if ($WithDebug -and $Static) { throw '-WithDebug is for the shared SDK.' }
$projectRoot = Split-Path $PSScriptRoot -Parent
$sdk = if ($SdkDir) { $SdkDir } else { Join-Path $projectRoot '.sdk' }
$hostQt = Get-QtSdkRoot -Static -SdkDir $sdk
$prefix = Get-QtSdkRoot -Static:$Static -Arch $Arch -SdkDir $sdk
if ($Arch -eq 'arm64' -and -not (Test-Path -LiteralPath (Join-Path $hostQt 'bin\moc.exe'))) { throw "Build the x64 static Qt first: $hostQt" }
$sources = Join-Path $sdk "src\$Version"
$build = Join-Path $sdk $(if ($Static) { "build-static-$Version-$Arch" } else { "build-shared-$Version" })
$base = "https://download.qt.io/official_releases/qt/$($Version.Substring(0, $Version.LastIndexOf('.')))/$Version/submodules"
# Added to qtbase with qt-configure-module; qtimageformats brings the WebP and TIFF plugins.
$addons = 'qtsvg', 'qtimageformats'

$ProgressPreference = 'SilentlyContinue'
New-Item -ItemType Directory -Force $sources | Out-Null
$sumsFile = Join-Path $sources 'md5sums.txt'
Invoke-WebRequest -UseBasicParsing "$base/md5sums.txt" -OutFile $sumsFile
$sums = Get-Content -LiteralPath $sumsFile
# Our changes to Qt, applied in name order after extracting: scripts\qt_patches\<module>\*.patch. A marker in the
# source tree names the patches it carries, so a tree extracted with other patches is not built by mistake.
$patchRoot = Join-Path $PSScriptRoot 'qt_patches'
foreach ($module in @('qtbase') + $addons) {
    $name = "$module-everywhere-src-$Version"
    $tree = Join-Path $sources $name
    $patches = @(Get-ChildItem -LiteralPath (Join-Path $patchRoot $module) -Filter '*.patch' -ErrorAction SilentlyContinue | Sort-Object Name)
    $stamp = ($patches | ForEach-Object { "$($_.Name) $((Get-FileHash -LiteralPath $_.FullName).Hash)" }) -join '; '
    $marker = Join-Path $tree '.jietuba-patches'
    if (Test-Path -LiteralPath $tree) {
        if ("$(Get-Content -LiteralPath $marker -Raw -ErrorAction SilentlyContinue)".Trim() -ne $stamp) { throw "$tree carries other patches than scripts\qt_patches; delete it to extract it again." }
        continue
    }
    $archive = Join-Path $sources "$name.tar.xz"
    Invoke-WebRequest -UseBasicParsing "$base/$name.tar.xz" -OutFile $archive
    $expected = ($sums | Where-Object { $_ -match "\s$name\.tar\.xz$" }) -replace '\s.*$', ''
    $actual = (Get-FileHash -Algorithm MD5 -LiteralPath $archive).Hash.ToLowerInvariant()
    if (-not $expected -or $actual -ne $expected) { throw "$name.tar.xz checksum mismatch" }
    & tar.exe -xf $archive -C $sources
    if ($LASTEXITCODE -ne 0) { throw "extracting $name failed" }
    Remove-Item -LiteralPath $archive
    # Inside a checkout (the default .sdk is in this repository) git apply takes the patch's paths from the
    # checkout's root and silently skips them; stopping repository discovery above the sources prevents that.
    $ceiling = $env:GIT_CEILING_DIRECTORIES
    $env:GIT_CEILING_DIRECTORIES = $sources
    foreach ($patch in $patches) {
        # Windows PowerShell 5 turns native stderr into terminating errors; the exit code decides.
        $ErrorActionPreference = 'Continue'
        $output = & git -C $tree apply --verbose --whitespace=nowarn $patch.FullName 2>&1 | Out-String
        # A skipped patch still exits 0.
        $applied = $LASTEXITCODE -eq 0 -and $output -notmatch 'Skipped patch'
        $ErrorActionPreference = 'Stop'
        if (-not $applied) { throw "applying $($patch.Name) to $name failed" }
    }
    $env:GIT_CEILING_DIRECTORIES = $ceiling
    Set-Content -LiteralPath $marker -Value $stamp -Encoding ascii
}

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vsRoot = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsRoot) { throw 'Install Visual Studio C++ Desktop tools first.' }
Import-Module (Join-Path $vsRoot 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $vsRoot -SkipAutomaticLocation -DevCmdArguments "-arch=$Arch -host_arch=x64" | Out-Null
$cmakeBin = Join-Path $vsRoot 'Common7\IDE\CommonExtensions\Microsoft\CMake'
$env:PATH = "$cmakeBin\CMake\bin;$cmakeBin\Ninja;$env:PATH"
# Windows PowerShell 5 turns native stderr into terminating errors; check exit codes instead.
$ErrorActionPreference = 'Continue'

function Invoke-Step([string]$What, [scriptblock]$Step) {
    & $Step
    if ($LASTEXITCODE -ne 0) { throw "$What failed: $LASTEXITCODE" }
}

# -static-runtime: no MSVC runtime DLLs next to the exe. -no-opengl: the app draws with the raster
# engine only. C++20 as the app: MSVC refuses to link zxing-cpp's coroutine ABI with C++17 code.
# -no-feature-timezone: the app needs only UTC, local time and fixed offsets; the zone backend brings
# about 4 MB of localized zone names, which Windows cannot leave out on their own.
function Test-Installed([string]$Module) { Test-Path -LiteralPath (Join-Path $prefix "sbom\$Module-$Version.spdx") }
if (-not (Test-Installed 'qtbase')) {
    $qtbase = Join-Path $build 'qtbase'
    New-Item -ItemType Directory -Force $qtbase | Out-Null
    Push-Location $qtbase
    $kind = @(if ($Static) { '-static', '-static-runtime', '-release' } elseif ($WithDebug) { '-debug-and-release' } else { '-release' })
    $cross = @()
    if ($Arch -eq 'arm64') { $cross = @('-platform', 'win32-arm64-msvc', '-qt-host-path', $hostQt, '--', '-DCMAKE_SYSTEM_NAME=Windows', '-DCMAKE_SYSTEM_PROCESSOR=ARM64') }
    Invoke-Step 'qtbase configure' { & (Join-Path $sources "qtbase-everywhere-src-$Version\configure.bat") -prefix $prefix @kind -nomake examples -nomake tests -no-opengl -no-feature-timezone -c++std c++20 @cross }
    Invoke-Step 'qtbase build' { & cmake --build . --parallel }
    Invoke-Step 'qtbase install' { & cmake --install . }
    Pop-Location
}

foreach ($module in $addons) {
    if (Test-Installed $module) { continue }
    $moduleBuild = Join-Path $build $module
    New-Item -ItemType Directory -Force $moduleBuild | Out-Null
    Push-Location $moduleBuild
    Invoke-Step "$module configure" { & (Join-Path $prefix 'bin\qt-configure-module.bat') (Join-Path $sources "$module-everywhere-src-$Version") }
    Invoke-Step "$module build" { & cmake --build . --parallel }
    Invoke-Step "$module install" { & cmake --install . }
    Pop-Location
}

New-Item -ItemType Directory -Force (Join-Path $prefix 'licenses') | Out-Null
foreach ($module in @('qtbase') + $addons) {
    Copy-Item -LiteralPath (Join-Path $sources "$module-everywhere-src-$Version\LICENSES") -Destination (Join-Path $prefix "licenses\$module") -Recurse -Force -ErrorAction Stop
}
# Lets qmake, qtpaths and windeployqt resolve the shared SDK relative to bin wherever it is restored.
if (-not $Static) { "[Paths]`nPrefix=..`n" | Set-Content -LiteralPath (Join-Path $prefix 'bin\qt.conf') -Encoding ascii }
if (Test-Path -LiteralPath $build) { Remove-Item -LiteralPath $build -Recurse -Force }
Write-Host "Ready: $prefix"
