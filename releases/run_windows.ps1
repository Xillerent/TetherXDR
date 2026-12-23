param([string]$VersionTag = "", [switch]$PrepareOnly, [switch]$Candidate, [switch]$ShowSelectedBuild)

$ErrorActionPreference = "Stop"
$releaseRoot = $PSScriptRoot
if ($Candidate -and -not $VersionTag) { throw "Choose an explicit version for a candidate." }
if (-not $VersionTag) {
    $refresh = Join-Path (Split-Path -Parent $releaseRoot) "windows\scripts\update_release_catalog.ps1"
    $catalog = & $refresh -PassThru
    if (-not $catalog.latestWindows) { throw "No archived Windows release is available." }
    $runtimeDir = Join-Path $releaseRoot "Windows"
    $exe = Join-Path $runtimeDir "TetherXDR.exe"
    if ($ShowSelectedBuild) {
        $info = (Get-Item -LiteralPath $exe).VersionInfo
        Write-Host "TetherXDR $($info.ProductVersion) Build $($info.FilePrivatePart)"
    }
    if ($PrepareOnly) {
        Write-Output $exe
    } elseif (!(Get-Process -Name TetherXDR -ErrorAction SilentlyContinue | Where-Object { $_.SessionId -eq [System.Diagnostics.Process]::GetCurrentProcess().SessionId })) {
        Start-Process -FilePath $exe -WorkingDirectory $runtimeDir -WindowStyle Normal
    }
    return
}
if ($VersionTag -notmatch '^v[0-9]+\.[0-9]+(?:\.[0-9]+)?(?:-[A-Za-z0-9.-]+)?$') {
    throw "Invalid version tag: $VersionTag"
}

$versionDir = Join-Path $releaseRoot $VersionTag
$packageDir = if ($Candidate) { "candidate" } else { "binaries" }
$runtimeName = if ($Candidate) { "candidate-windows" } else { "windows" }
$package = Join-Path $versionDir (Join-Path $packageDir ("TetherXDR-Windows-x64-" + $VersionTag + ".zip"))
$runtimeDir = Join-Path $versionDir (Join-Path "runtime" $runtimeName)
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
    if ($Candidate) {
        $running = @(Get-Process -Name TetherXDR -ErrorAction SilentlyContinue)
        if ($running.Count -gt 0) {
            if ($running.Count -eq 1 -and $running[0].Path -and
                (Get-FileHash -LiteralPath $running[0].Path).Hash -eq (Get-FileHash -LiteralPath $exe).Hash) {
                Write-Output "$VersionTag candidate is already running."
                return
            }
            throw "Close the currently running TetherXDR before starting the $VersionTag candidate."
        }
    }
    Start-Process -FilePath $exe -WorkingDirectory $runtimeDir
}
