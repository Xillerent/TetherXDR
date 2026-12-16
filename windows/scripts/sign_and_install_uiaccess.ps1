#Requires -RunAsAdministrator
<#
.SYNOPSIS
    Self-signs TetherXDR.exe with a local machine-trusted certificate, embeds uiAccess="true",
    and installs into C:\Program Files\TetherXDR so Windows Ink (PT_PEN) works inside elevated
    Photoshop / Clip Studio Paint / Maya / Blender windows without UIPI blocking.
#>
param(
    [string]$SourceDir = (Join-Path $PSScriptRoot "..\out\build-release\Release"),
    [string]$InstallDir = "C:\Program Files\TetherXDR"
)

$ErrorActionPreference = "Stop"
$exeSrc = Join-Path $SourceDir "TetherXDR.exe"
if (-not (Test-Path $exeSrc)) {
    throw "Built TetherXDR.exe not found at $exeSrc. Run build_windows.ps1 first."
}

# Require the protected installation directory and SDK before changing trust.
$programFiles = [IO.Path]::GetFullPath([Environment]::GetFolderPath("ProgramFiles")).TrimEnd('\')
$InstallDir = [IO.Path]::GetFullPath($InstallDir).TrimEnd('\')
if (-not $InstallDir.StartsWith($programFiles + "\", [StringComparison]::OrdinalIgnoreCase)) {
    throw "UIAccess installation must be under Program Files."
}
$mtExe = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\bin" -Recurse -Filter "mt.exe" -ErrorAction SilentlyContinue |
    Where-Object { $_.FullName -match "x64" } | Sort-Object FullName -Descending | Select-Object -First 1
if (-not $mtExe) { throw "Windows SDK mt.exe is required for UIAccess." }

# 1. Create or reuse local self-signed code signing certificate
$certSubject = "CN=TetherXDR Local UIAccess Dev"
$cert = Get-ChildItem Cert:\LocalMachine\My | Where-Object { $_.Subject -eq $certSubject } | Select-Object -First 1
if (-not $cert) {
    Write-Host "[1/4] Generating local code-signing certificate..." -ForegroundColor Cyan
    $cert = New-SelfSignedCertificate `
        -Type CodeSigningCert `
        -Subject $certSubject `
        -CertStoreLocation "Cert:\LocalMachine\My" `
        -NotAfter (Get-Date).AddYears(5)

    $tmpCer = Join-Path $env:TEMP "TetherXDR_Local.cer"
    Export-Certificate -Cert $cert -FilePath $tmpCer -Force | Out-Null
    Import-Certificate -FilePath $tmpCer -CertStoreLocation "Cert:\LocalMachine\Root" | Out-Null
    Import-Certificate -FilePath $tmpCer -CertStoreLocation "Cert:\LocalMachine\TrustedPublisher" | Out-Null
    Remove-Item $tmpCer -Force
}

# 2. Copy binary & UI to secure Program Files path (required by Windows for uiAccess=true)
Write-Host "[2/4] Copying build to $InstallDir ..." -ForegroundColor Cyan
New-Item -ItemType Directory -Force -Path $InstallDir | Out-Null
foreach ($item in "TetherXDR.exe", "ui", "docs", "vdd") {
    Copy-Item -LiteralPath (Join-Path $SourceDir $item) -Destination $InstallDir -Recurse -Force
}

# 3. Embed uiAccess="true" manifest using Windows SDK mt.exe if available
$targetExe = Join-Path $InstallDir "TetherXDR.exe"
$manifestPath = Join-Path $env:TEMP "tetherxdr_uiaccess.manifest"
@"
<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0">
  <trustInfo xmlns="urn:schemas-microsoft-com:asm.v3">
    <security>
      <requestedPrivileges>
        <requestedExecutionLevel level="asInvoker" uiAccess="true"/>
      </requestedPrivileges>
    </security>
  </trustInfo>
  <application xmlns="urn:schemas-microsoft-com:asm.v3">
    <windowsSettings>
      <dpiAware xmlns="http://schemas.microsoft.com/SMI/2005/WindowsSettings">true/pm</dpiAware>
      <dpiAwareness xmlns="http://schemas.microsoft.com/SMI/2016/WindowsSettings">PerMonitorV2</dpiAwareness>
    </windowsSettings>
  </application>
</assembly>
"@ | Set-Content -Path $manifestPath -Encoding UTF8

& $mtExe.FullName -manifest $manifestPath -outputresource:"$targetExe;#1"
if ($LASTEXITCODE -ne 0) { throw "Manifest embedding failed." }

# 4. Authenticode sign the executable
Write-Host "[4/4] Signing $targetExe ..." -ForegroundColor Cyan
$signature = Set-AuthenticodeSignature -FilePath $targetExe -Certificate $cert -HashAlgorithm SHA256
if ($signature.Status -ne "Valid") { throw "Signing failed: $($signature.StatusMessage)" }

Write-Host "Installed & signed for UIAccess Windows Ink: $targetExe" -ForegroundColor Green
