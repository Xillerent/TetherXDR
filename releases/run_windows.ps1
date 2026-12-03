param([string]$VersionTag = "", [switch]$PrepareOnly)

$ErrorActionPreference = "Stop"
$releaseRoot = $PSScriptRoot
if (-not $VersionTag) {
    $catalog = Get-Content -LiteralPath (Join-Path $releaseRoot "latest.json") -Raw | ConvertFrom-Json
    $VersionTag = $catalog.latestWindows
    if (-not $VersionTag) { throw "No Windows release is available in latest.json." }
}
if ($VersionTag -notmatch '^v[0-9]+\.[0-9]+\.[0-9]+(?:-[A-Za-z0-9.-]+)?$') {
    throw "Invalid version tag: $VersionTag"
}

$versionDir = Join-Path $releaseRoot $VersionTag
$package = Join-Path $versionDir ("binaries\TetherXDR-Windows-x64-" + $VersionTag + ".zip")
$runtimeDir = Join-Path $versionDir "runtime\windows"
$exe = Join-Path $runtimeDir "TetherXDR.exe"
if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) {
    if (-not (Test-Path -LiteralPath $package -PathType Leaf)) { throw "Windows package not found for ${VersionTag}: $package" }
    if (Test-Path -LiteralPath $runtimeDir) { throw "Runtime directory is incomplete: $runtimeDir" }
    $runtimeParent = Split-Path -Parent $runtimeDir
    New-Item -ItemType Directory -Force -Path $runtimeParent | Out-Null
    $staging = Join-Path $runtimeParent ("pending-" + [guid]::NewGuid())
    Expand-Archive -LiteralPath $package -DestinationPath $staging
    foreach ($required in @("TetherXDR.exe", "ui\index.html")) {
        if (-not (Test-Path -LiteralPath (Join-Path $staging $required) -PathType Leaf)) {
            throw "Release archive is missing $required. Incomplete runtime at $staging"
        }
    }
    [IO.Directory]::Move($staging, $runtimeDir)
}
if (-not (Test-Path -LiteralPath (Join-Path $runtimeDir "ui\index.html") -PathType Leaf)) {
    throw "Runtime is missing its UI: $runtimeDir"
}
if ($PrepareOnly) {
    Write-Output $exe
} else {
    Start-Process -FilePath $exe -WorkingDirectory $runtimeDir
}
