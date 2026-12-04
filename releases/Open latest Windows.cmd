@echo off
powershell.exe -NoLogo -NoProfile -File "%~dp0run_windows.ps1"
if errorlevel 1 pause
