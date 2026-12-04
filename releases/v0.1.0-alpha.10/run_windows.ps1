$ErrorActionPreference = "Stop"
& (Join-Path (Split-Path -Parent $PSScriptRoot) "run_windows.ps1") -VersionTag "v0.1.0-alpha.10"
