param(
    [Parameter(Mandatory=$true)][string]$InputFile,
    [Parameter(Mandatory=$true)][string]$OutputDirectory,
    [Parameter(Mandatory=$true)][int]$Width,
    [Parameter(Mandatory=$true)][int]$Height,
    [Parameter(Mandatory=$true)][int]$Frames,
    [switch]$VerifyPattern,
    [switch]$VerifyChromaPattern
)

$ErrorActionPreference = 'Stop'
$inputPath = (Resolve-Path -LiteralPath $InputFile).Path
$outDir = (Resolve-Path -LiteralPath $OutputDirectory).Path
$ffmpeg = Join-Path (Split-Path $PSScriptRoot -Parent) 'out\ffmpeg.exe'
$ffprobe = Join-Path (Split-Path $PSScriptRoot -Parent) 'out\ffprobe.exe'
if (!(Test-Path -LiteralPath $ffmpeg)) { $ffmpeg = (Get-Command ffmpeg -ErrorAction Stop).Source }
if (!(Test-Path -LiteralPath $ffprobe)) { $ffprobe = (Get-Command ffprobe -ErrorAction Stop).Source }

$probeText = & $ffprobe -v error -select_streams v:0 -count_frames `
    -show_entries stream=codec_name,width,height,pix_fmt,nb_read_frames `
    -of json $inputPath
if ($LASTEXITCODE -ne 0) { throw "ffprobe failed for $inputPath (exit $LASTEXITCODE)" }
$probe = ($probeText -join "`n") | ConvertFrom-Json
$stream = $probe.streams | Select-Object -First 1
if (!$stream) { throw "No video stream found in $inputPath" }
if ($stream.codec_name -ne 'hevc' -or $stream.width -ne $Width -or $stream.height -ne $Height -or
    $stream.pix_fmt -ne 'yuv420p10le' -or [int]$stream.nb_read_frames -ne $Frames) {
    throw "Unexpected stream metadata: codec=$($stream.codec_name), size=$($stream.width)x$($stream.height), pix_fmt=$($stream.pix_fmt), frames=$($stream.nb_read_frames)"
}

$rawPath = Join-Path $outDir ([IO.Path]::GetFileNameWithoutExtension($inputPath) + '.verify.raw')
try {
    & $ffmpeg -v error -y -i $inputPath -map 0:v:0 -fps_mode passthrough -pix_fmt yuv420p10le -f rawvideo $rawPath
    if ($LASTEXITCODE -ne 0) { throw "ffmpeg decode failed for $inputPath (exit $LASTEXITCODE)" }
    $bytesPerFrame = [int64]$Width * $Height * 3
    $expectedLength = $bytesPerFrame * $Frames
    $file = [IO.File]::OpenRead($rawPath)
    try {
        if ($file.Length -ne $expectedLength) { throw "Decoded length $($file.Length) != expected $expectedLength" }
        $reader = [IO.BinaryReader]::new($file)
        if ($VerifyPattern) {
            $barRgb = @(@(0,0,0),@(0,0,255),@(0,255,0),@(0,255,255),@(255,0,0),@(255,0,255),@(255,255,0),@(255,255,255))
            $barExpected = foreach ($rgb in $barRgb) {
                [int][Math]::Round((16 + 219 * (0.2126*$rgb[0]/255 + 0.7152*$rgb[1]/255 + 0.0722*$rgb[2]/255)) * 1023 / 255)
            }
            $markerExpected = [int][Math]::Round((16 + 219 * (0.2126 + 0.7152 * (128.0/255.0))) * 1023 / 255)
            for ($f=0; $f -lt $Frames; $f++) {
                $base = [int64]$f * $bytesPerFrame
                $rowOffset = $base + [int64]($Height / 2) * $Width * 2
                for ($i=0; $i -lt 8; $i++) {
                    $x = [int][Math]::Floor((2*$i+1)*$Width/(2*8))
                    $file.Position = $rowOffset + 2*$x
                    $actual = $reader.ReadUInt16()
                    if ([Math]::Abs($actual - $barExpected[$i]) -gt 100) {
                        throw "Frame $f bar $i luma $actual differs from expected $($barExpected[$i])"
                    }
                }
                $markerX = 60 + (($f * 185) % ($Width - 180)) + 40
                $file.Position = $base + [int64]190 * $Width * 2 + 2*$markerX
                $marker = $reader.ReadUInt16()
                if ([Math]::Abs($marker - $markerExpected) -gt 100) {
                    throw "Frame $f moving marker luma $marker differs from expected $markerExpected"
                }
            }
        }
        if ($VerifyChromaPattern) {
            $r = 1.0; $g = 128.0/255.0; $b = 0.0
            $y = 0.2126*$r + 0.7152*$g + 0.0722*$b
            $cb = ($b - $y) / 1.8556
            $cr = ($r - $y) / 1.5748
            $cbExpected = [int][Math]::Round((128 + 224*$cb)*1023/255)
            $crExpected = [int][Math]::Round((128 + 224*$cr)*1023/255)
            for ($f=0; $f -lt $Frames; $f++) {
                $base = [int64]$f * $bytesPerFrame
                $markerX = 60 + (($f * 185) % ($Width - 180)) + 40
                $file.Position = $base + [int64]190 * $Width * 2 + 2*$markerX
                $cbActual = $reader.ReadUInt16()
                $file.Position = $base + [int64](($Height / 2) + 190) * $Width * 2 + 2*$markerX
                $crActual = $reader.ReadUInt16()
                if ([Math]::Abs($cbActual - $cbExpected) -gt 120 -or [Math]::Abs($crActual - $crExpected) -gt 120) {
                    throw "Frame $f chroma marker Cb/Cr $cbActual/$crActual differs from expected $cbExpected/$crExpected"
                }
            }
        }
    } finally { $file.Dispose() }
} finally {
    Remove-Item -LiteralPath $rawPath -Force -ErrorAction SilentlyContinue
}

[pscustomobject]@{
    file = $inputPath
    codec = $stream.codec_name
    width = $stream.width
    height = $stream.height
    pixel_format = $stream.pix_fmt
    decoded_frames = [int]$stream.nb_read_frames
    bars_and_dynamic_marker = [bool]$VerifyPattern
    stacked_chroma_marker = [bool]$VerifyChromaPattern
} | ConvertTo-Json -Compress
