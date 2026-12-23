param(
    [Parameter(Mandatory = $true)]
    [string]$VersionTag,
    [Parameter(Mandatory = $true)]
    [string]$Package
)

$ErrorActionPreference = "Stop"
$releaseRoot = (Resolve-Path -LiteralPath $PSScriptRoot).ProviderPath
$runtime = Join-Path $releaseRoot "Windows"
$previous = Join-Path $releaseRoot ".windows-runtime-previous"
$exe = Join-Path $runtime "TetherXDR.exe"
$ui = Join-Path $runtime "ui\index.html"
$marker = ".tetherxdr-package.json"

function Assert-ReleaseChild([string]$Path) {
    $absolute = [IO.Path]::GetFullPath($Path)
    if ([IO.Path]::GetDirectoryName($absolute) -ne $releaseRoot) {
        throw "Runtime path is outside the release directory: $absolute"
    }
    $item = Get-Item -LiteralPath $absolute -Force -ErrorAction SilentlyContinue
    if ($item -and (!$item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint))) {
        throw "Expected a regular runtime directory: $absolute"
    }
}

Assert-ReleaseChild $runtime
Assert-ReleaseChild $previous
if (!(Test-Path -LiteralPath $runtime) -and (Test-Path -LiteralPath $previous)) {
    [IO.Directory]::Move($previous, $runtime)
}

$packageHash = (Get-FileHash -LiteralPath $Package -Algorithm SHA256).Hash
$productTag = $VersionTag -replace '-build[.-]?[0-9]+$', ''
$buildNumber = if ($VersionTag -match '-build[.-]?([0-9]+)$') { [long]$Matches[1] } else { $null }
$manifest = Join-Path (Split-Path -Parent (Split-Path -Parent $Package)) "artifacts.json"
if (Test-Path -LiteralPath $manifest -PathType Leaf) {
    $details = Get-Content -LiteralPath $manifest -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($null -ne $details.buildNumber) {
        if ($null -ne $buildNumber -and $buildNumber -ne [long]$details.buildNumber) {
            throw "Build number mismatch between $VersionTag and its release manifest."
        }
        $buildNumber = [long]$details.buildNumber
    }
    $expected = $details.artifacts | Where-Object file -eq ([IO.Path]::GetFileName($Package)) | Select-Object -First 1
    if (!$expected -or $expected.sha256 -ne $packageHash) {
        throw "The Windows archive does not match its release manifest: $Package"
    }
}

if (Test-Path -LiteralPath $runtime) {
    $markerPath = Join-Path $runtime $marker
    if (!(Test-Path -LiteralPath $markerPath -PathType Leaf)) {
        throw "The fixed Windows directory already contains an unmanaged runtime: $runtime"
    }
    try {
        $installed = Get-Content -LiteralPath $markerPath -Raw -Encoding UTF8 | ConvertFrom-Json
    } catch {
        $installed = $null
    }
    if ($installed.versionTag -eq $VersionTag -and $installed.packageSha256 -eq $packageHash -and
        (Test-Path -LiteralPath $exe -PathType Leaf) -and (Test-Path -LiteralPath $ui -PathType Leaf) -and
        ($null -eq $buildNumber -or (Get-Item -LiteralPath $exe).VersionInfo.FilePrivatePart -eq $buildNumber) -and
        (Get-FileHash -LiteralPath $exe).Hash -eq $installed.exeSha256 -and
        (Get-FileHash -LiteralPath $ui).Hash -eq $installed.uiSha256) {
        if (Test-Path -LiteralPath $previous) {
            Remove-Item -LiteralPath $previous -Recurse -Force -ErrorAction SilentlyContinue
        }
        return
    }
}

if (Get-Process -Name TetherXDR -ErrorAction SilentlyContinue | Where-Object { !$_.Path -or $_.Path -eq $exe }) {
    throw "Close the TetherXDR window running from $runtime and retry the update."
}

$staging = Join-Path $releaseRoot (".windows-runtime-pending-" + [guid]::NewGuid())
Assert-ReleaseChild $staging
try {
    Expand-Archive -LiteralPath $Package -DestinationPath $staging
    $newExe = Join-Path $staging "TetherXDR.exe"
    $newUi = Join-Path $staging "ui\index.html"
    foreach ($required in @($newExe, $newUi)) {
        if (!(Test-Path -LiteralPath $required -PathType Leaf)) {
            throw "Incomplete Windows package: missing $required"
        }
    }
    if (!(Select-String -LiteralPath $newUi -SimpleMatch ($productTag -replace "^v", "") -Quiet)) {
        throw "The Windows UI version does not match $VersionTag."
    }
    $versionInfo = (Get-Item -LiteralPath $newExe).VersionInfo
    if ($versionInfo.ProductVersion -and ($versionInfo.ProductVersion -replace '^v', '') -ne ($productTag -replace '^v', '')) {
        throw "The Windows executable version does not match $VersionTag."
    }
    if ($null -ne $buildNumber -and $versionInfo.FilePrivatePart -ne $buildNumber) {
        throw "Expected Windows Build $buildNumber, found $($versionInfo.FilePrivatePart)."
    }

    if (Test-Path -LiteralPath $runtime) {
        foreach ($stateFile in @("webview2_data", "tetherxdr.log")) {
            $statePath = Join-Path $runtime $stateFile
            if (Test-Path -LiteralPath $statePath) {
                Copy-Item -LiteralPath $statePath -Destination (Join-Path $staging $stateFile) -Recurse
            }
        }
    }
    [ordered]@{
        versionTag = $VersionTag
        buildNumber = $buildNumber
        packageSha256 = $packageHash
        exeSha256 = (Get-FileHash -LiteralPath $newExe).Hash
        uiSha256 = (Get-FileHash -LiteralPath $newUi).Hash
    } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $staging $marker) -Encoding utf8

    if (Test-Path -LiteralPath $previous) { Remove-Item -LiteralPath $previous -Recurse -Force }
    if (Test-Path -LiteralPath $runtime) { [IO.Directory]::Move($runtime, $previous) }
    try {
        [IO.Directory]::Move($staging, $runtime)
    } catch {
        if (Test-Path -LiteralPath $previous) { [IO.Directory]::Move($previous, $runtime) }
        throw
    }
    if (Test-Path -LiteralPath $previous) {
        Remove-Item -LiteralPath $previous -Recurse -Force -ErrorAction SilentlyContinue
    }
} finally {
    if (Test-Path -LiteralPath $staging) { Remove-Item -LiteralPath $staging -Recurse -Force }
}
