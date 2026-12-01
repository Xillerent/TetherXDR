param(
    [ValidateSet("Debug", "Release")]
    [string]$Config = "Release",
    [switch]$IncludeTests
)

$ErrorActionPreference = "Stop"
$winDir = Split-Path -Parent $PSScriptRoot
$buildDir = Join-Path $winDir "build"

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

$testOption = if ($IncludeTests) { "ON" } else { "OFF" }
& $cmakeExe -S $winDir -B $buildDir -G "Visual Studio 17 2022" -A x64 "-DTETHERXDR_BUILD_TESTS=$testOption"
if ($LASTEXITCODE -ne 0) { throw "CMake configuration failed (exit $LASTEXITCODE)." }
& $cmakeExe --build $buildDir --config $Config --parallel
if ($LASTEXITCODE -ne 0) { throw "CMake build failed (exit $LASTEXITCODE)." }

$exeOut = Join-Path $buildDir "$Config\TetherXDR.exe"
if (-not (Test-Path $exeOut)) {
    throw "Build completed but $exeOut was not produced."
}
Write-Host "BUILD SUCCESS: $exeOut" -ForegroundColor Green
