@echo off
powershell.exe -NoLogo -NoProfile -File "%~dp0..\run_windows.ps1" -VersionTag v0.1.0-alpha.13 -Candidate
if errorlevel 1 pause
