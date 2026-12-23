param([switch]$PassThru)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$releaseRoot = Join-Path $root "releases"
# A trailing build label identifies a package, not a pre-release channel.
function Get-ArchiveBuildNumber([string]$Directory, [string]$Tag) {
    $manifest = Join-Path $Directory "artifacts.json"
    if (Test-Path -LiteralPath $manifest -PathType Leaf) {
        try {
            $metadata = Get-Content -LiteralPath $manifest -Raw -Encoding UTF8 | ConvertFrom-Json
            if ($null -ne $metadata.buildNumber) {
                if ("$($metadata.buildNumber)" -notmatch '^[0-9]+$') { throw "Invalid buildNumber" }
                return [long]$metadata.buildNumber
            }
        } catch {
            Write-Warning "Skipping invalid release manifest for $Tag. $($_.Exception.Message)"
            return $null
        }
    }
    if ($Tag -match '-build[.-]?([0-9]+)$') { return [long]$Matches[1] }
    return 0L
}
$lockPath = Join-Path $releaseRoot ".windows-runtime.lock"
$releaseLock = [IO.File]::Open($lockPath, [IO.FileMode]::OpenOrCreate, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
try {
    $entries = @(Get-ChildItem -LiteralPath $releaseRoot -Directory | ForEach-Object {
        $tag = $_.Name
        if ($tag -notmatch '^v\d+\.\d+(?:\.\d+)?(?:-[A-Za-z0-9-]+(?:\.[A-Za-z0-9-]+)*)?$') { return }
        $binaryDir = Join-Path $_.FullName "binaries"
        $windowsName = "TetherXDR-Windows-x64-$tag.zip"
        $ipadosName = "TetherXDR-iPadOS-$tag-unsigned.ipa"
        $windows = Test-Path -LiteralPath (Join-Path $binaryDir $windowsName) -PathType Leaf
        $ipados = Test-Path -LiteralPath (Join-Path $binaryDir $ipadosName) -PathType Leaf
        if ($windows -or $ipados) {
            $build = Get-ArchiveBuildNumber $_.FullName $tag
            if ($null -eq $build) { return }
            [ordered]@{
                versionTag = $tag
                buildNumber = $build
                windows = $windows
                ipados = $ipados
                windowsPath = if ($windows) { "$tag/binaries/$windowsName" } else { $null }
                ipadosPath = if ($ipados) { "$tag/binaries/$ipadosName" } else { $null }
            }
        }
    })
    $ordered = @($entries | Sort-Object -Descending -Property {
        [version](($_["versionTag"] -split "-", 2)[0].Substring(1))
    }, {
        if (($_["versionTag"] -replace '-build[.-]?[0-9]+$', '').Contains("-")) { 0 } else { 1 }
    }, {
        $suffix = (($_["versionTag"] -replace '-build[.-]?[0-9]+$', '') -split "-", 2)[1]
        ($suffix -split "\." | ForEach-Object {
            if ($_ -match '^\d+$') { "0" + $_.PadLeft(16, "0") } else { "1" + $_ }
        }) -join "."
    }, { $_["buildNumber"] }, { $_["versionTag"] })
    $latest = $ordered | Where-Object { $_["windows"] -and $_["ipados"] } | Select-Object -First 1
    # A verified local Windows test may supersede its paired baseline on this PC.
    # The opt-in expires as soon as the paired release changes.
    $windowsEntry = $latest
    $localPath = Join-Path $releaseRoot ".windows-local.json"
    if ($latest -and (Test-Path -LiteralPath $localPath -PathType Leaf)) {
        $localChoice = Get-Content -LiteralPath $localPath -Raw -Encoding UTF8 | ConvertFrom-Json
        if ($localChoice.baseTag -eq $latest["versionTag"]) {
            $candidate = $ordered | Where-Object { $_["versionTag"] -eq $localChoice.versionTag -and $_["windows"] } | Select-Object -First 1
            if ($candidate -and $candidate["buildNumber"] -gt $latest["buildNumber"] -and
                ($candidate["versionTag"] -split "-", 2)[0] -eq ($latest["versionTag"] -split "-", 2)[0]) {
                $localZip = Join-Path $releaseRoot $candidate["windowsPath"]
                if ((Get-FileHash -LiteralPath $localZip -Algorithm SHA256).Hash -ne $localChoice.sha256) {
                    throw "Local Windows package hash mismatch."
                }
                $windowsEntry = $candidate
            }
        }
    }
    $catalog = [ordered]@{
        schemaVersion = 1
        latest = if ($latest) { $latest["versionTag"] } else { $null }
        latestWindows = if ($windowsEntry) { $windowsEntry["versionTag"] } else { $null }
        latestWindowsBuildNumber = if ($windowsEntry) { $windowsEntry["buildNumber"] } else { $null }
        latestBuildNumber = if ($latest) { $latest["buildNumber"] } else { $null }
        latestIPadOS = if ($latest) { $latest["versionTag"] } else { $null }
        releases = $ordered
    }

    if ($windowsEntry) {
        $package = Join-Path $releaseRoot $windowsEntry["windowsPath"]
        & (Join-Path $releaseRoot "sync_windows_runtime.ps1") -VersionTag $catalog.latestWindows -Package $package
    }

    $destination = Join-Path $releaseRoot "latest.json"
    $json = $catalog | ConvertTo-Json -Depth 6
    $previousJson = if (Test-Path -LiteralPath $destination) { Get-Content -LiteralPath $destination -Raw -Encoding UTF8 }
    if (!$previousJson -or $previousJson.TrimEnd() -ne $json) {
        $temporary = Join-Path $releaseRoot ("latest.pending-" + [guid]::NewGuid() + ".json")
        $backup = Join-Path $releaseRoot ("latest.backup-" + [guid]::NewGuid() + ".json")
        try {
            $json | Set-Content -LiteralPath $temporary -Encoding utf8
            if (Test-Path -LiteralPath $destination) {
                [IO.File]::Replace($temporary, $destination, $backup)
            } else {
                [IO.File]::Move($temporary, $destination)
            }
        } finally {
            if (Test-Path -LiteralPath $temporary) { Remove-Item -LiteralPath $temporary }
            if (Test-Path -LiteralPath $backup) { Remove-Item -LiteralPath $backup }
        }
        Write-Host "Release catalog updated -> $destination" -ForegroundColor Cyan
    }
    if ($PassThru) { [pscustomobject]$catalog }
} finally {
    $releaseLock.Dispose()
}
