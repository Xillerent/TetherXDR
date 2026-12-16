param(
    [ValidateSet("Debug", "Release")][string]$Config = "Release",
    [string]$BuildDir = "",
    [string]$OutputDir = ""
)

$ErrorActionPreference = "Stop"
$windows = Split-Path -Parent $PSScriptRoot
$output = if ($OutputDir) { [IO.Path]::GetFullPath($OutputDir) } else { Join-Path $windows "out\verification" }
if (-not $BuildDir) { $BuildDir = Join-Path $windows "out\build-release" }
$bin = Join-Path ([IO.Path]::GetFullPath($BuildDir)) $Config
$streams = Join-Path $output "hevc"
New-Item -ItemType Directory -Force -Path $output | Out-Null
New-Item -ItemType Directory -Force -Path $streams | Out-Null

foreach ($name in "tetherxdr_transport_loopback", "tetherxdr_gpu_smoke") {
    $program = Join-Path $bin "$name.exe"
    if (-not (Test-Path -LiteralPath $program)) { throw "Build using build_windows.ps1 -IncludeTests first: $program" }
    $arguments = @()
    if ($name -eq "tetherxdr_gpu_smoke") { $arguments = @("--out", $streams) }
    & $program @arguments *> (Join-Path $output "$name.log")
    if ($LASTEXITCODE -ne 0) { throw "$name failed (exit $LASTEXITCODE). See $output." }
}

$probe = Get-Command ffprobe -ErrorAction SilentlyContinue
if (-not $probe) { throw "ffprobe is required for HEVC verification." }
if ($probe) {
    foreach ($name in "base_single", "base_dual", "chroma_dual") {
        $stream = Join-Path $streams "$name.hevc"
        $expectedHeight = if ($name -eq "chroma_dual") { 3336 } else { 1668 }
        $json = & $probe.Source -v error -select_streams v:0 -count_frames -show_entries stream=codec_name,profile,pix_fmt,width,height,nb_read_frames -of json $stream
        if ($LASTEXITCODE -ne 0) { throw "ffprobe failed for $name" }
        $details = ($json | ConvertFrom-Json).streams[0]
        if ($details.codec_name -ne "hevc" -or $details.profile -ne "Main 10" -or
            $details.pix_fmt -ne "yuv420p10le" -or $details.width -ne 2420 -or
            $details.height -ne $expectedHeight -or [int]$details.nb_read_frames -lt 3) {
            throw "Unexpected HEVC output in $stream ($($details | ConvertTo-Json -Compress))"
        }
        $json | Set-Content -Encoding utf8 (Join-Path $output "$name.ffprobe.json")
    }
}
Write-Output "Windows transport and GPU verification passed. Evidence: $output"
