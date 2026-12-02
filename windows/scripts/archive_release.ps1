param(
    [Parameter(Mandatory = $true)]
    [ValidatePattern('^[A-Za-z0-9][A-Za-z0-9._-]*$')]
    [string]$VersionTag, # e.g. v0.1.0-alpha
    [string]$IpaPath = "",
    [string]$WindowsBuildDir = ""
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$relDir = Join-Path $root "releases\$VersionTag"
$binDir = Join-Path $relDir "binaries"
New-Item -ItemType Directory -Force -Path $binDir | Out-Null

$winRelease = if ($WindowsBuildDir) {
    (Resolve-Path -LiteralPath $WindowsBuildDir -ErrorAction Stop).Path
} else {
    Join-Path $root "windows\out\build-release\Release"
}
if (Test-Path (Join-Path $winRelease "TetherXDR.exe")) {
    $winZip = Join-Path $binDir "TetherXDR-Windows-x64-$VersionTag.zip"
    $items = @("TetherXDR.exe", "ui", "docs", "vdd") | ForEach-Object { Join-Path $winRelease $_ }
    $tempZip = Join-Path $binDir ("pending-" + [guid]::NewGuid() + ".zip")
    try {
        Compress-Archive -LiteralPath $items -DestinationPath $tempZip
        if (Test-Path -LiteralPath $winZip) {
            [IO.File]::Replace($tempZip, $winZip, [System.Management.Automation.Language.NullString]::Value)
        } else {
            [IO.File]::Move($tempZip, $winZip)
        }
    } finally {
        if (Test-Path -LiteralPath $tempZip) { Remove-Item -LiteralPath $tempZip }
    }
    Write-Host "Archived Windows build -> $winZip" -ForegroundColor Green
}

if ($IpaPath -and (Test-Path $IpaPath)) {
    $ipaDst = Join-Path $binDir "TetherXDR-iPadOS-$VersionTag-unsigned.ipa"
    Copy-Item $IpaPath $ipaDst -Force
    Write-Host "Archived iPadOS IPA -> $ipaDst" -ForegroundColor Green
}

# Snapshot customized VDD settings & protocol header for complete reproducibility
Copy-Item (Join-Path $root "windows\vdd\vdd_settings_tetherxdr.xml") (Join-Path $relDir "vdd_settings_snapshot.xml") -Force
Copy-Item (Join-Path $root "protocol\tetherxdr_protocol.h") (Join-Path $relDir "protocol_snapshot.h") -Force
Write-Host "Release snapshot archived cleanly under $relDir" -ForegroundColor Cyan
