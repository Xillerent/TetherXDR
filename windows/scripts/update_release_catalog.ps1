$ErrorActionPreference = "Stop"
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$releaseRoot = Join-Path $root "releases"
$releaseEntries = @(Get-ChildItem -LiteralPath $releaseRoot -Directory | ForEach-Object {
    $tag = $_.Name
    $binaryDir = Join-Path $_.FullName "binaries"
    $windows = Get-ChildItem -LiteralPath $binaryDir -Filter "TetherXDR-Windows-x64-*.zip" -File -ErrorAction SilentlyContinue | Select-Object -First 1
    $ipados = Get-ChildItem -LiteralPath $binaryDir -Filter "TetherXDR-iPadOS-*.ipa" -File -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($windows -or $ipados) {
        [ordered]@{ versionTag = $tag; windows = [bool]$windows; ipados = [bool]$ipados; windowsPath = if ($windows) { ("{0}/binaries/{1}" -f $tag, $windows.Name) } else { $null }; ipadosPath = if ($ipados) { ("{0}/binaries/{1}" -f $tag, $ipados.Name) } else { $null } }
    }
})
$ordered = @($releaseEntries | Sort-Object { if ($_['versionTag'] -match '-alpha\.(\d+)$') { [int]$Matches[1] } elseif ($_['versionTag'] -match '-alpha$') { 0 } else { -1 } } -Descending)
$latestWindows = $null
$latestIPadOS = $null
foreach ($entry in $ordered) {
    if (-not $latestWindows -and $entry["windows"]) { $latestWindows = $entry["versionTag"] }
    if (-not $latestIPadOS -and $entry["ipados"]) { $latestIPadOS = $entry["versionTag"] }
}
$catalog = [ordered]@{
    schemaVersion = 1
    latest = if ($ordered.Count) { $ordered[0]["versionTag"] } else { $null }
    latestWindows = $latestWindows
    latestIPadOS = $latestIPadOS
    releases = $ordered
}
$destination = Join-Path $releaseRoot "latest.json"
$temporary = Join-Path $releaseRoot ("latest.pending-" + [guid]::NewGuid() + ".json")
$backup = Join-Path $releaseRoot ("latest.backup-" + [guid]::NewGuid() + ".json")
try {
    $catalog | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $temporary -Encoding utf8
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
