param(
    [ValidateSet("Debug", "Release")]
    [string]$Config = "Release",
    [switch]$IncludeTests,
    [string]$BuildDir = "",
    [switch]$EnableWebRtc,
    [string]$DependencyDir = ""
)

$ErrorActionPreference = "Stop"
$winDir = Split-Path -Parent $PSScriptRoot
if (-not $BuildDir) {
    # Keep imported build trees (which may contain user binaries and stale absolute paths) intact.
    $BuildDir = Join-Path $winDir "out\build-release"
}
$buildDir = [IO.Path]::GetFullPath($BuildDir)

# Locate Visual Studio Build Tools CMake & vcvarsall automatically
$vsWhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vsWhere)) {
    throw "Visual Studio Installer (vswhere.exe) not found. Please install VS 2022 Build Tools first."
}
$vsPath = & $vsWhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsPath) {
    throw "MSVC x64 C++ Build Tools not found in Visual Studio installation."
}

$cmakeExe = Join-Path $vsPath "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
if (-not (Test-Path $cmakeExe)) {
    $cmd = Get-Command cmake -ErrorAction SilentlyContinue
    if ($cmd) { $cmakeExe = $cmd.Source } else { throw "cmake.exe not found." }
}

Write-Host "Using VS: $vsPath" -ForegroundColor Cyan
Write-Host "Using CMake: $cmakeExe" -ForegroundColor Cyan
Write-Host "Using build tree: $buildDir" -ForegroundColor Cyan

# Never configure into a cache generated from a different checkout.
$cacheFile = Join-Path $buildDir "CMakeCache.txt"
if (Test-Path -LiteralPath $cacheFile) {
    $cacheSource = Select-String -LiteralPath $cacheFile -Pattern '^CMAKE_HOME_DIRECTORY:INTERNAL=' |
        Select-Object -First 1
    $expectedSource = [IO.Path]::GetFullPath($winDir).TrimEnd('\')
    if (-not $cacheSource) {
        throw "Cannot verify the source path in existing build cache. Choose a fresh -BuildDir."
    }
    $cachedSourcePath = [IO.Path]::GetFullPath($cacheSource.Line.Substring($cacheSource.Line.IndexOf('=') + 1)).TrimEnd('\')
    if ($cachedSourcePath -ine $expectedSource) {
        throw "Build cache points at another source tree ($($cacheSource.Line)). Choose a fresh -BuildDir."
    }
}

$testOption = if ($IncludeTests) { "ON" } else { "OFF" }
$cmakeArgs = @("-S", $winDir, "-B", $buildDir, "-G", "Visual Studio 17 2022", "-A", "x64", "-DTETHERXDR_BUILD_TESTS=$testOption")
if ($EnableWebRtc) {
    $cmakeArgs += "-DTETHERXDR_ENABLE_WEBRTC=ON"
    if (-not $DependencyDir) { $DependencyDir = Join-Path $winDir "out\webrtc" }
    $DependencyDir = [IO.Path]::GetFullPath($DependencyDir)
    $toolchain = Join-Path $DependencyDir "vcpkg\scripts\buildsystems\vcpkg.cmake"
    $channel = Join-Path $DependencyDir "libdatachannel-src"
    if ((Test-Path -LiteralPath $toolchain) -and (Test-Path -LiteralPath $channel)) {
        $cmakeArgs += @("-DCMAKE_TOOLCHAIN_FILE=$toolchain", "-DVCPKG_TARGET_TRIPLET=x64-windows-static-md", "-DFETCHCONTENT_SOURCE_DIR_LIBDATACHANNEL=$channel")
    } else { throw "WebRTC dependencies missing under $DependencyDir" }
} else { $cmakeArgs += "-DTETHERXDR_ENABLE_WEBRTC=OFF" }
& $cmakeExe @cmakeArgs
if ($LASTEXITCODE -ne 0) { throw "CMake configuration failed (exit $LASTEXITCODE)." }
& $cmakeExe --build $buildDir --config $Config --parallel
if ($LASTEXITCODE -ne 0) { throw "CMake build failed (exit $LASTEXITCODE)." }

$exeOut = Join-Path $buildDir "$Config\TetherXDR.exe"
if (-not (Test-Path $exeOut)) {
    throw "Build completed but $exeOut was not produced."
}
Write-Host "BUILD SUCCESS: $exeOut" -ForegroundColor Green
