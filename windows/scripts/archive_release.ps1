param(
    [Parameter(Mandatory = $true)]
    [ValidatePattern('^v[0-9]+\.[0-9]+(?:\.[0-9]+)?(?:-[A-Za-z0-9.-]+)?$')]
    [string]$VersionTag,
    [string]$IpaPath = "",
    [string]$WindowsBuildDir = ""
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$meta = Get-Content -LiteralPath (Join-Path $root "release-version.json") -Raw -Encoding UTF8 | ConvertFrom-Json
if ($VersionTag -ne $meta.versionTag) {
    throw "VersionTag '$VersionTag' does not match release-version.json ('$($meta.versionTag)')."
}
$relDir = Join-Path $root ("releases\" + $VersionTag)
$binDir = Join-Path $relDir "binaries"
$winRelease = if ($WindowsBuildDir) { (Resolve-Path -LiteralPath $WindowsBuildDir -ErrorAction Stop).Path } else { Join-Path $relDir "build\windows\Release" }
$exe = Join-Path $winRelease "TetherXDR.exe"
$ipaSource = if ($IpaPath) { (Resolve-Path -LiteralPath $IpaPath -ErrorAction Stop).Path } else { "" }
if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) { throw "Expected Windows executable not found: $exe" }
if ($ipaSource -and -not $ipaSource.EndsWith(".ipa", [StringComparison]::OrdinalIgnoreCase)) { throw "iPadOS input must be an .ipa file." }
$exeVersion = (Get-Item -LiteralPath $exe).VersionInfo
if ($exeVersion.ProductVersion -ne $VersionTag -or $exeVersion.ProductPrivatePart -ne $meta.buildNumber) {
    throw "Windows executable version or build differs from release-version.json."
}

$winZip = Join-Path $binDir ("TetherXDR-Windows-x64-" + $VersionTag + ".zip")
$ipaDst = if ($ipaSource) { Join-Path $binDir ("TetherXDR-iPadOS-" + $VersionTag + "-unsigned.ipa") } else { "" }
foreach ($path in @($winZip, $ipaDst, (Join-Path $relDir "artifacts.json"), (Join-Path $relDir "protocol_snapshot.h"), (Join-Path $relDir "vdd_settings_snapshot.xml"))) {
    if ($path -and (Test-Path -LiteralPath $path)) { throw "Refusing to overwrite an existing release file: $path" }
}
foreach ($item in @("ui", "docs", "vdd")) {
    if (-not (Test-Path -LiteralPath (Join-Path $winRelease $item))) { throw "Incomplete Windows output: missing $item under $winRelease" }
}

New-Item -ItemType Directory -Force -Path $binDir | Out-Null
$tempZip = Join-Path $binDir ("pending-" + [guid]::NewGuid() + ".zip")
try {
    $items = @("TetherXDR.exe", "ui", "docs", "vdd") | ForEach-Object { Join-Path $winRelease $_ }
    $relayDir = Join-Path $winRelease "relay"
    if (Test-Path -LiteralPath $relayDir -PathType Container) { $items += $relayDir }
    Compress-Archive -LiteralPath $items -DestinationPath $tempZip
    [IO.File]::Move($tempZip, $winZip)
} finally {
    if (Test-Path -LiteralPath $tempZip) { Remove-Item -LiteralPath $tempZip }
}
if ($ipaSource) { Copy-Item -LiteralPath $ipaSource -Destination $ipaDst }

Copy-Item -LiteralPath (Join-Path $root "windows\vdd\vdd_settings_tetherxdr.xml") -Destination (Join-Path $relDir "vdd_settings_snapshot.xml")
Copy-Item -LiteralPath (Join-Path $root "protocol\tetherxdr_protocol.h") -Destination (Join-Path $relDir "protocol_snapshot.h")
$artifactFiles = @(Get-ChildItem -LiteralPath $binDir -File | Sort-Object Name | ForEach-Object {
    $hash = Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256
    [ordered]@{ file = $_.Name; bytes = $_.Length; sha256 = $hash.Hash.ToLowerInvariant() }
})
$manifest = [ordered]@{
    versionTag = $VersionTag
    version = $meta.version
    buildNumber = $meta.buildNumber
    createdUtc = [DateTime]::UtcNow.ToString("o")
    artifacts = $artifactFiles
}
$manifest | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $relDir "artifacts.json") -Encoding utf8

& (Join-Path $PSScriptRoot "update_release_catalog.ps1")

Write-Host "Archived Windows package -> $winZip" -ForegroundColor Green
if ($ipaDst) { Write-Host "Archived iPadOS package -> $ipaDst" -ForegroundColor Green }
Write-Host "Release catalog updated -> $(Join-Path $root 'releases\latest.json')" -ForegroundColor Cyan
