param([string]$Root = (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)))
$ErrorActionPreference = 'Stop'
$Root = (Resolve-Path -LiteralPath $Root).ProviderPath
$fixture = Join-Path ([IO.Path]::GetTempPath()) ('tetherxdr-catalog-test-' + [guid]::NewGuid())
$failures = New-Object 'System.Collections.Generic.List[string]'
$null = New-Item -ItemType Directory -Path $fixture
function New-TestCase([string]$Name) {
    $case = Join-Path $fixture $Name
    $scripts = Join-Path $case 'windows/scripts'
    $releases = Join-Path $case 'releases'
    $null = New-Item -ItemType Directory -Path $scripts, $releases -Force
    Copy-Item -LiteralPath (Join-Path $Root 'windows/scripts/update_release_catalog.ps1') -Destination $scripts
    Copy-Item -LiteralPath (Join-Path $Root 'releases/run_windows.ps1') -Destination $releases
    Copy-Item -LiteralPath (Join-Path $Root 'releases/Open latest Windows.cmd') -Destination $releases
    'param([string]$VersionTag, [string]$Package)
@{ versionTag = $VersionTag; package = $Package } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $PSScriptRoot "sync-call.json") -Encoding UTF8' |
        Set-Content -LiteralPath (Join-Path $releases 'sync_windows_runtime.ps1') -Encoding UTF8
    return $case
}
function Add-TestRelease([string]$Case, [string]$Tag, [int]$Build = 0, [bool]$Windows = $true, [bool]$IPad = $true) {
    $dir = Join-Path $Case ("releases/$Tag")
    $bin = Join-Path $dir 'binaries'
    $null = New-Item -ItemType Directory -Path $bin -Force
    if ($Windows) { 'fixture' | Set-Content -LiteralPath (Join-Path $bin "TetherXDR-Windows-x64-$Tag.zip") }
    if ($IPad) { 'fixture' | Set-Content -LiteralPath (Join-Path $bin "TetherXDR-iPadOS-$Tag-unsigned.ipa") }
    if ($Build -gt 0) {
        @{ buildNumber = $Build; artifacts = @() } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $dir 'artifacts.json') -Encoding UTF8
    }
}
function Assert-Latest([string]$Case, [string]$Expected) {
    try {
        $release = Join-Path $Case 'releases'
        $output = & (Join-Path $release 'run_windows.ps1') -PrepareOnly
        $catalog = Get-Content -LiteralPath (Join-Path $release 'latest.json') -Raw | ConvertFrom-Json
        $sync = Get-Content -LiteralPath (Join-Path $release 'sync-call.json') -Raw | ConvertFrom-Json
        if ($catalog.latest -ne $Expected -or $catalog.latestWindows -ne $Expected -or $catalog.latestIPadOS -ne $Expected -or $sync.versionTag -ne $Expected) {
            throw "expected $Expected; catalog=$($catalog.latest), sync=$($sync.versionTag)"
        }
        if ($sync.package -ne (Join-Path $release "$Expected/binaries/TetherXDR-Windows-x64-$Expected.zip")) { throw 'incorrect package' }
        if ($output -ne (Join-Path $release 'Windows/TetherXDR.exe')) { throw 'incorrect PrepareOnly output' }
        Write-Host "PASS $Expected"
    } catch {
        $failures.Add("$Case : $($_.Exception.Message)")
        Write-Host "FAIL $Expected : $($_.Exception.Message)"
    }
}
try {
    $case = New-TestCase 'paired-builds'
    Add-TestRelease $case 'v1.0.11' 80
    Add-TestRelease $case 'v1.0.11-build81' 81
    Assert-Latest $case 'v1.0.11-build81'
    $case = New-TestCase 'numeric-builds'
    Add-TestRelease $case 'v1.0.11-build99' 99
    Add-TestRelease $case 'v1.0.11-build100' 100
    Assert-Latest $case 'v1.0.11-build100'
    $case = New-TestCase 'higher-manifest-build-without-suffix'
    Add-TestRelease $case 'v1.0.11' 101
    Add-TestRelease $case 'v1.0.11-build99' 99
    Assert-Latest $case 'v1.0.11'
    $case = New-TestCase 'partial-ipad-only'
    Add-TestRelease $case 'v1.0.11-build81' 81
    Add-TestRelease $case 'v1.0.11-build82' 82 $false $true
    Assert-Latest $case 'v1.0.11-build81'
    $case = New-TestCase 'suffix-no-manifest'
    Add-TestRelease $case 'v1.0.11' 80
    Add-TestRelease $case 'v1.0.11-build81'
    Assert-Latest $case 'v1.0.11-build81'
    $case = New-TestCase 'incomplete'
    Add-TestRelease $case 'v1.0.11' 80
    Add-TestRelease $case 'v1.0.11-build81' 81 $true $false
    Add-TestRelease $case 'v1.0.12' 90 $false $true
    Assert-Latest $case 'v1.0.11'
    $case = New-TestCase 'version-first'
    Add-TestRelease $case 'v1.0.11-build100' 100
    Add-TestRelease $case 'v1.0.12' 1
    Assert-Latest $case 'v1.0.12'
    $case = New-TestCase 'stable-alpha'
    Add-TestRelease $case 'v1.0.11'
    Add-TestRelease $case 'v1.0.11-alpha.10'
    Assert-Latest $case 'v1.0.11'
    $case = New-TestCase 'alpha-order'
    Add-TestRelease $case 'v1.0.11-alpha.9'
    Add-TestRelease $case 'v1.0.11-alpha.10'
    Assert-Latest $case 'v1.0.11-alpha.10'
    $case = New-TestCase 'same-alpha'
    Add-TestRelease $case 'v1.0.11-alpha.2' 80
    Add-TestRelease $case 'v1.0.11-alpha.2-build90' 90
    Assert-Latest $case 'v1.0.11-alpha.2-build90'
} finally {
    $absolute = [IO.Path]::GetFullPath($fixture)
    $tempPrefix = [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\') + '\'
    if ($absolute.StartsWith($tempPrefix, [StringComparison]::OrdinalIgnoreCase) -and (Split-Path -Leaf $absolute) -like 'tetherxdr-catalog-test-*') {
        Remove-Item -LiteralPath $absolute -Recurse -Force
    }
}
if ($failures.Count) { throw "$($failures.Count) test(s) failed." }
