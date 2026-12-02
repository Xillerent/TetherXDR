param(
    [Parameter(Mandatory = $true)]
    [ValidateRange(1, 2147483647)]
    [int]$ProcessId,

    [Parameter(Mandatory = $true)]
    [ValidateRange(1, 3600)]
    [int]$Seconds,

    [Parameter(Mandatory = $true)]
    [string]$CsvPath
)

$ErrorActionPreference = 'Stop'

function Get-ProcessGpuSnapshot {
    param([int]$TargetProcessId)

    $snapshot = @{}
    try {
        $rows = Get-CimInstance -Namespace 'root/cimv2' `
            -ClassName 'Win32_PerfRawData_GPUPerformanceCounters_GPUEngine' -ErrorAction Stop
        foreach ($row in $rows) {
            $counterName = [string]$row.Name
            if ([string]::IsNullOrWhiteSpace($counterName)) {
                $counterName = [string]$row.InstanceName
            }
            if ($counterName -notmatch '(?i)(?:^|_)pid_(\d+)_') { continue }
            if ([int]$Matches[1] -ne $TargetProcessId) { continue }
            if ($counterName -notmatch '(?i)engtype_(3D|Copy|VideoEncode)(?:_|$)') { continue }

            $engineType = switch -Regex ($Matches[1]) {
                '(?i)^3D$' { 'GPU3D'; break }
                '(?i)^Copy$' { 'GPUCopy'; break }
                '(?i)^VideoEncode$' { 'GPUVideoEncode'; break }
            }
            if (-not $engineType) { continue }

            $snapshot[$counterName] = [pscustomobject]@{
                Type       = $engineType
                Running    = [double]$row.RunningTime
                Timestamp  = [double]$row.Timestamp_Sys100NS
            }
        }
    }
    catch {
        # GPU counters are optional; unavailable or inaccessible engines stay blank in the CSV.
    }
    return ,$snapshot
}

function Get-GpuEngineUtilization {
    param(
        [hashtable]$Previous,
        [hashtable]$Current
    )

    $rates = @{}
    foreach ($engineType in 'GPU3D', 'GPUCopy', 'GPUVideoEncode') {
        $rates[$engineType] = $null
    }
    foreach ($instanceName in $Current.Keys) {
        if (-not $Previous.ContainsKey($instanceName)) { continue }
        $old = $Previous[$instanceName]
        $new = $Current[$instanceName]
        if ($new.Timestamp -le $old.Timestamp -or $new.Running -lt $old.Running) { continue }

        $percent = 100.0 * ($new.Running - $old.Running) / ($new.Timestamp - $old.Timestamp)
        $percent = [math]::Max(0.0, [math]::Min(100.0, $percent))
        if ($null -eq $rates[$new.Type] -or $percent -gt $rates[$new.Type]) {
            $rates[$new.Type] = [math]::Round($percent, 2)
        }
    }
    return $rates
}

$process = Get-Process -Id $ProcessId -ErrorAction Stop
$previousGpu = Get-ProcessGpuSnapshot -TargetProcessId $ProcessId
$process = Get-Process -Id $ProcessId -ErrorAction Stop
$previousCpuSeconds = $process.TotalProcessorTime.TotalSeconds
$previousSampleSeconds = 0.0
$clock = [System.Diagnostics.Stopwatch]::StartNew()
$rows = [System.Collections.Generic.List[object]]::new()

for ($sampleIndex = 1; $sampleIndex -le $Seconds; $sampleIndex++) {
    $targetSeconds = [double]$sampleIndex
    while ($clock.Elapsed.TotalSeconds -lt $targetSeconds) {
        $remainingMs = [int][math]::Max(1, [math]::Min(100, ($targetSeconds - $clock.Elapsed.TotalSeconds) * 1000))
        Start-Sleep -Milliseconds $remainingMs
    }

    $currentGpu = Get-ProcessGpuSnapshot -TargetProcessId $ProcessId
    $process = Get-Process -Id $ProcessId -ErrorAction Stop
    $sampleSeconds = $clock.Elapsed.TotalSeconds
    $elapsed = $sampleSeconds - $previousSampleSeconds
    $cpuSeconds = $process.TotalProcessorTime.TotalSeconds
    $gpuRates = Get-GpuEngineUtilization -Previous $previousGpu -Current $currentGpu

    $rows.Add([pscustomobject]@{
        Timestamp             = (Get-Date).ToString('o')
        ProcessId             = $ProcessId
        IntervalSeconds       = [math]::Round($elapsed, 3)
        CpuCores               = [math]::Round(($cpuSeconds - $previousCpuSeconds) / $elapsed, 3)
        WorkingSetMB           = [math]::Round($process.WorkingSet64 / 1MB, 2)
        PrivateMemoryMB        = [math]::Round($process.PrivateMemorySize64 / 1MB, 2)
        GPU3DPercent           = $gpuRates['GPU3D']
        GPUCopyPercent         = $gpuRates['GPUCopy']
        GPUVideoEncodePercent  = $gpuRates['GPUVideoEncode']
    })

    $previousGpu = $currentGpu
    $previousCpuSeconds = $cpuSeconds
    $previousSampleSeconds = $sampleSeconds
}

$resolvedCsvPath = [System.IO.Path]::GetFullPath($CsvPath)
$parentDirectory = [System.IO.Path]::GetDirectoryName($resolvedCsvPath)
if (-not [System.IO.Directory]::Exists($parentDirectory)) {
    [System.IO.Directory]::CreateDirectory($parentDirectory) | Out-Null
}
$temporaryPath = "$resolvedCsvPath.$([guid]::NewGuid().ToString('N')).tmp"
try {
    $rows | Export-Csv -LiteralPath $temporaryPath -NoTypeInformation -Encoding UTF8
    Move-Item -LiteralPath $temporaryPath -Destination $resolvedCsvPath -Force
}
catch {
    if (Test-Path -LiteralPath $temporaryPath) {
        Remove-Item -LiteralPath $temporaryPath -Force
    }
    throw
}

Write-Output "Wrote $($rows.Count) samples for PID $ProcessId to $resolvedCsvPath"
