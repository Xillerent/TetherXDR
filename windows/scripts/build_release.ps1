param(
    [ValidateSet("Debug", "Release")]
    [string]$Config = "Release",
    [switch]$IncludeTests,
    [string]$IpaPath = ""
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$meta = Get-Content -LiteralPath (Join-Path $root "release-version.json") -Raw | ConvertFrom-Json
$marketingVersion = "$($meta.major).$($meta.minor).$($meta.patch)"
$ipadProject = Get-Content -LiteralPath (Join-Path $root "ipados\project.yml") -Raw
$marketingPattern = '(?m)^\s*MARKETING_VERSION:\s*"' + [regex]::Escape($marketingVersion) + '"\s*$'
$buildPattern = '(?m)^\s*CURRENT_PROJECT_VERSION:\s*"' + [regex]::Escape([string]$meta.buildNumber) + '"\s*$'
if ($ipadProject -notmatch $marketingPattern -or $ipadProject -notmatch $buildPattern) {
    throw "iPadOS version metadata does not match release-version.json."
}
$versionDir = Join-Path $root ("releases\" + $meta.versionTag)
$buildDir = Join-Path $versionDir "build\windows"

if ((Test-Path -LiteralPath (Join-Path $versionDir "binaries") -PathType Container) -and
    (Get-ChildItem -LiteralPath (Join-Path $versionDir "binaries") -Force | Measure-Object).Count -gt 0) {
    throw "Release package directory already exists for $($meta.versionTag); refusing to overwrite a historical release."
}

& (Join-Path $PSScriptRoot "build_windows.ps1") -Config $Config -IncludeTests:$IncludeTests -BuildDir $buildDir
if ($LASTEXITCODE -ne 0) { throw "Windows build failed (exit $LASTEXITCODE)." }
$compiledUi = Get-Content -LiteralPath (Join-Path $buildDir "$Config\ui\index.html") -Raw
if (-not $compiledUi.Contains($meta.versionTag)) { throw "Windows UI badge does not match release-version.json ($($meta.versionTag))." }

$archiveArgs = @("-VersionTag", $meta.versionTag, "-WindowsBuildDir", (Join-Path $buildDir $Config))
if ($IpaPath) { $archiveArgs += @("-IpaPath", $IpaPath) }
& (Join-Path $PSScriptRoot "archive_release.ps1") @archiveArgs
if ($LASTEXITCODE -ne 0) { throw "Release archive failed (exit $LASTEXITCODE)." }

Write-Host "Release prepared at $versionDir" -ForegroundColor Green
