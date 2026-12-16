param([switch]$PassThru)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$releaseRoot = Join-Path $root "releases"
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
            [ordered]@{
                versionTag = $tag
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
        if ($_["versionTag"].Contains("-")) { 0 } else { 1 }
    }, {
        $suffix = ($_["versionTag"] -split "-", 2)[1]
        ($suffix -split "\." | ForEach-Object {
            if ($_ -match '^\d+$') { "0" + $_.PadLeft(16, "0") } else { "1" + $_ }
        }) -join "."
    })
    $latest = $ordered | Where-Object { $_["windows"] -and $_["ipados"] } | Select-Object -First 1
    $catalog = [ordered]@{
        schemaVersion = 1
        latest = if ($latest) { $latest["versionTag"] } else { $null }
        latestWindows = if ($latest) { $latest["versionTag"] } else { $null }
        latestIPadOS = if ($latest) { $latest["versionTag"] } else { $null }
        releases = $ordered
    }

    if ($latest) {
        $package = Join-Path $releaseRoot $latest["windowsPath"]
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
