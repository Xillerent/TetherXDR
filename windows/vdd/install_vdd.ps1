#Requires -RunAsAdministrator
<#
.SYNOPSIS
    Installs the bundled, signed MttVDD 25.7.23 package without replacing an existing VDD configuration.
.DESCRIPTION
    This script installs only the explicitly identified Root\MttVDD display device. The packaged
    host saves the detached Windows topology so the driver is ready for temporary session use.
#>
[CmdletBinding()]
param([string]$LogPath)

if ($LogPath) { Start-Transcript -LiteralPath $LogPath -Force | Out-Null }

$ErrorActionPreference = 'Stop'
$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$driverDir = Join-Path $scriptDir 'downloaded\25.7.23\VirtualDisplayDriver'
$infPath = Join-Path $driverDir 'MttVDD.inf'
$dllPath = Join-Path $driverDir 'MttVDD.dll'
$catalogPath = Join-Path $driverDir 'mttvdd.cat'
$templatePath = Join-Path $scriptDir 'vdd_settings_tetherxdr.xml'
$registryPath = 'HKLM:\SOFTWARE\MikeTheTech\VirtualDisplayDriver'
$expectedSignerThumbprint = '3CF8CF26D8BA266C3A483AB7D26D4A818E317D76'
$expectedNefconZipSha256 = '812BAE7ED7DFB7D6D2284BC7DE2F8CCEBC92ED2A0B1AE893C53B337096E50C1A'

function Assert-ValidMttSignature([string]$Path) {
    $signature = Get-AuthenticodeSignature -FilePath $Path
    if ($signature.Status -ne 'Valid' -or
        $signature.SignerCertificate.Thumbprint -ne $expectedSignerThumbprint) {
        throw "Signature validation failed for '$Path' (status=$($signature.Status), signer=$($signature.SignerCertificate.Subject))."
    }
}

function Get-MttVddDevices {
    Get-PnpDevice -PresentOnly -Class Display -ErrorAction SilentlyContinue | Where-Object {
        $device = $_
        $ids = (Get-PnpDeviceProperty -InstanceId $device.InstanceId -KeyName 'DEVPKEY_Device_HardwareIds' -ErrorAction SilentlyContinue).Data
        @($ids | Where-Object { [string]::Equals($_, 'Root\MttVDD', [StringComparison]::OrdinalIgnoreCase) }).Count -gt 0
    }
}

if (-not [Environment]::Is64BitOperatingSystem) {
    throw 'The bundled MttVDD package is NTamd64-only; this installer requires 64-bit Windows.'
}
foreach ($path in @($infPath, $dllPath, $catalogPath, $templatePath)) {
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { throw "Required package file not found: $path" }
}

# Verify package identity and signing before touching the system driver store or registry.
$inf = Get-Content -LiteralPath $infPath -Raw
if ($inf -notmatch '(?im)^\[Standard\.NTamd64\]' -or
    $inf -notmatch '(?im)^%DeviceName%=\s*MyDevice_Install,\s*Root\\MttVDD\b' -or
    $inf -notmatch '(?im)^CatalogFile=MttVDD\.cat\s*$' -or
    $inf -notmatch '(?im)^UmdfLibraryVersion=2\.25\.0' -or
    $inf -notmatch '(?im)^UmdfExtensions\s*=\s*IddCx0102') {
    throw 'The INF does not match the expected amd64 Root\MttVDD / UMDF / IddCx package contract.'
}
Assert-ValidMttSignature $catalogPath
Assert-ValidMttSignature $dllPath

# The bundled driver needs Windows' UMDF/Indirect Display components and the VC runtime.
$dependencies = @(
    (Join-Path $env:WINDIR 'System32\drivers\WUDFRd.sys'),
    (Join-Path $env:WINDIR 'System32\drivers\IndirectKmd.sys'),
    (Join-Path $env:WINDIR 'System32\drivers\UMDF\IddCx.dll'),
    (Join-Path $env:WINDIR 'System32\vcruntime140.dll'),
    (Join-Path $env:WINDIR 'System32\msvcp140.dll')
)
$missingDependencies = @($dependencies | Where-Object { -not (Test-Path -LiteralPath $_ -PathType Leaf) })
if ($missingDependencies.Count -gt 0) {
    throw "MttVDD prerequisites are missing: $($missingDependencies -join ', ')"
}

# Preserve a pre-existing custom VDD path and XML file. The driver's own XML reader honors VDDPATH.
$existingVddPath = $null
if (Test-Path -LiteralPath $registryPath) {
    $existingVddPath = (Get-ItemProperty -LiteralPath $registryPath -Name VDDPATH -ErrorAction SilentlyContinue).VDDPATH
}
$configDir = if ([string]::IsNullOrWhiteSpace($existingVddPath)) { 'C:\VirtualDisplayDriver' } else { $existingVddPath }
$configPath = Join-Path $configDir 'vdd_settings.xml'

# Acquire and validate the pinned x64 NefCon tool before any live configuration changes.
$tempRoot = Join-Path $env:TEMP ('TetherXDR\NefCon-1.17.40-' + [guid]::NewGuid().ToString('N'))
$null = New-Item -ItemType Directory -Force -Path $tempRoot
try {
    $nefconZip = Join-Path $tempRoot 'nefcon_v1.17.40.zip'
    $downloadUri = 'https://github.com/nefarius/nefcon/releases/download/v1.17.40/nefcon_v1.17.40.zip'
    Invoke-WebRequest -Uri $downloadUri -OutFile $nefconZip -UseBasicParsing
    $actualNefconZipSha256 = (Get-FileHash -LiteralPath $nefconZip -Algorithm SHA256).Hash
    if ($actualNefconZipSha256 -ne $expectedNefconZipSha256) {
        throw "NefCon release archive SHA-256 mismatch (expected $expectedNefconZipSha256, got $actualNefconZipSha256)."
    }
    Expand-Archive -LiteralPath $nefconZip -DestinationPath $tempRoot -Force
    $nefconPath = Join-Path $tempRoot 'x64\nefconw.exe'
    if (-not (Test-Path -LiteralPath $nefconPath -PathType Leaf)) {
        throw "The pinned NefCon archive did not contain x64\nefconw.exe: $downloadUri"
    }
    # A fresh folder/config is created only when absent; existing XML and registry values are preserved.
    if (-not (Test-Path -LiteralPath $configPath -PathType Leaf)) {
        New-Item -ItemType Directory -Force -Path $configDir | Out-Null
        Copy-Item -LiteralPath $templatePath -Destination $configPath
    }
    if (-not (Test-Path -LiteralPath $registryPath)) { New-Item -Path $registryPath -Force | Out-Null }
    if ([string]::IsNullOrWhiteSpace($existingVddPath)) {
        New-ItemProperty -LiteralPath $registryPath -Name VDDPATH -PropertyType String -Value $configDir -Force | Out-Null
    }

    Write-Host 'Installing only Root\MttVDD (virtual monitor count is left as configured)...' -ForegroundColor Cyan
    # NefCon's devcon-compatible install command stages the INF and creates/updates the exact root device.
    # --no-duplicates prevents repeated runs from accumulating additional Root\MttVDD nodes.
    $install = Start-Process -FilePath $nefconPath -Wait -PassThru -WindowStyle Hidden -ArgumentList @(
        'install', ('"{0}"' -f $infPath), 'Root\MttVDD', '--no-duplicates')
    $nativeExitCode = $install.ExitCode
    if ($nativeExitCode -eq 3010) {
        throw 'NefCon reported ERROR_SUCCESS_REBOOT_REQUIRED (3010). Reboot Windows before retrying.'
    }
    if ($nativeExitCode -ne 0) {
        throw "NefCon installation failed with native exit code $nativeExitCode. No device-count or display-topology command was issued."
    }

    $deadline = (Get-Date).AddSeconds(10)
    $devices = @()
    do {
        $devices = @(Get-MttVddDevices)
        if ($devices.Count -gt 0) { break }
        Start-Sleep -Milliseconds 250
    } while ((Get-Date) -lt $deadline)
    if ($devices.Count -eq 0) {
        throw 'NefCon exited successfully, but no display device reports the exact Root\MttVDD hardware ID. Inspect Device Manager before retrying.'
    }
    $devices | Format-Table Status, FriendlyName, InstanceId -AutoSize
    $hostExe = Join-Path (Split-Path $scriptDir -Parent) 'TetherXDR.exe'
    if (Test-Path -LiteralPath $hostExe -PathType Leaf) {
        $initialize = Start-Process -FilePath $hostExe -ArgumentList '--initialize-display' -Wait -PassThru -WindowStyle Hidden
        if ($initialize.ExitCode -ne 0) {
            throw 'MttVDD was installed, but the Windows idle topology could not be saved. Open TetherXDR in your desktop session to retry.'
        }
    } else {
        Write-Warning 'Open the built TetherXDR host once to save the detached Windows display topology.'
    }
    Write-Host "MttVDD package installed. Existing driver configuration preserved." -ForegroundColor Green
}
finally {
    if (Test-Path -LiteralPath $tempRoot) {
        $resolved = (Resolve-Path -LiteralPath $tempRoot).Path
        $expectedParent = [IO.Path]::GetFullPath((Join-Path $env:TEMP 'TetherXDR'))
        if ((Split-Path -Parent $resolved) -eq $expectedParent -and
            (Split-Path -Leaf $resolved) -match '^NefCon-1\.17\.40-[0-9a-f]{32}$') {
            Remove-Item -LiteralPath $resolved -Recurse -Force
        }
    }
}
