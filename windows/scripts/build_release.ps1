param(
    [ValidateSet("Debug", "Release")]
    [string]$Config = "Release",
    [switch]$IncludeTests,
    [string]$DependencyDir = "",
    [Parameter(Mandatory = $true)]
    [string]$IpaPath
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$meta = Get-Content -LiteralPath (Join-Path $root "release-version.json") -Raw -Encoding UTF8 | ConvertFrom-Json
$IpaPath = (Resolve-Path -LiteralPath $IpaPath).Path
if (-not (Test-Path -LiteralPath $IpaPath -PathType Leaf) -or [IO.Path]::GetExtension($IpaPath) -ine ".ipa") {
    throw "IpaPath must point to an existing iPadOS .ipa file."
}
$marketingVersion = "$($meta.major).$($meta.minor).$($meta.patch)"
$ipadProject = Get-Content -LiteralPath (Join-Path $root "ipados\project.yml") -Raw -Encoding UTF8
$marketingPattern = '(?m)^\s*MARKETING_VERSION:\s*"' + [regex]::Escape($marketingVersion) + '"\s*$'
$buildPattern = '(?m)^\s*CURRENT_PROJECT_VERSION:\s*"' + [regex]::Escape([string]$meta.buildNumber) + '"\s*$'
$releasePattern = '(?m)^\s*TETHERXDR_RELEASE_VERSION:\s*"' + [regex]::Escape($meta.version) + '"\s*$'
if ($ipadProject -notmatch $marketingPattern -or $ipadProject -notmatch $buildPattern -or $ipadProject -notmatch $releasePattern) {
    throw "iPadOS version metadata does not match release-version.json."
}
$versionDir = Join-Path $root ("releases\" + $meta.versionTag)
$buildDir = Join-Path $versionDir "build\windows"

if ((Test-Path -LiteralPath (Join-Path $versionDir "binaries") -PathType Container) -and
    (Get-ChildItem -LiteralPath (Join-Path $versionDir "binaries") -Force | Measure-Object).Count -gt 0) {
    throw "Release package directory already exists for $($meta.versionTag); refusing to overwrite a historical release."
}

& (Join-Path $PSScriptRoot "build_windows.ps1") -Config $Config -IncludeTests:$IncludeTests -EnableWebRtc -DependencyDir $DependencyDir -BuildDir $buildDir
if ($LASTEXITCODE -ne 0) { throw "Windows build failed (exit $LASTEXITCODE)." }
$compiledUi = Get-Content -LiteralPath (Join-Path $buildDir "$Config\ui\index.html") -Raw -Encoding UTF8
if (-not $compiledUi.Contains([string]$meta.displayVersion)) { throw "Windows UI badge does not match release-version.json ($($meta.versionTag))." }

& (Join-Path $PSScriptRoot "archive_release.ps1") -VersionTag $meta.versionTag -WindowsBuildDir (Join-Path $buildDir $Config) -IpaPath $IpaPath
if ($LASTEXITCODE -ne 0) { throw "Release archive failed (exit $LASTEXITCODE)." }

Write-Host "Release prepared at $versionDir" -ForegroundColor Green
