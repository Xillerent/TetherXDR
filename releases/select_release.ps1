$ErrorActionPreference = "Stop"
$catalogPath = Join-Path $PSScriptRoot "latest.json"
if (-not (Test-Path -LiteralPath $catalogPath)) { throw "Release catalog not found: $catalogPath" }
$catalog = Get-Content -LiteralPath $catalogPath -Raw -Encoding UTF8 | ConvertFrom-Json
$entries = @($catalog.releases)
if (-not $entries.Count) { throw "No packaged releases are indexed yet." }
Write-Host "Latest: $($catalog.latest)" -ForegroundColor Cyan
for ($i = 0; $i -lt $entries.Count; $i++) {
    Write-Host ("[{0}] {1}  Windows:{2}  iPad:{3}" -f ($i + 1), $entries[$i].versionTag, [bool]$entries[$i].windows, [bool]$entries[$i].ipados)
}
$choice = Read-Host "Enter a release number to open its packages (blank opens latest)"
if ($choice -and ($choice -notmatch '^\d+$' -or [int]$choice -lt 1 -or [int]$choice -gt $entries.Count)) { throw "Invalid release selection." }
$selected = if ($choice) { $entries[[int]$choice - 1] } else { $entries | Where-Object versionTag -eq $catalog.latest | Select-Object -First 1 }
if (-not $selected) { throw "Invalid release selection." }
$target = Join-Path (Join-Path $PSScriptRoot $selected.versionTag) "binaries"
Start-Process explorer.exe -ArgumentList $target
