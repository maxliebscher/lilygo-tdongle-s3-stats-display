@echo off
setlocal
cd /d "%~dp0.."
powershell.exe -NoProfile -ExecutionPolicy Bypass -STA -File "%~dp0wakestick-stats-runner.ps1"
