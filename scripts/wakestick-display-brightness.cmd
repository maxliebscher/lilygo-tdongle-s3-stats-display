@echo off
setlocal

set "BRIGHTNESS=%~1"
if "%BRIGHTNESS%"=="" set "BRIGHTNESS=50"

set "URL=%~2"
if "%URL%"=="" set "URL=http://192.168.4.1"

powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0wakestick-display-brightness.ps1" -Brightness %BRIGHTNESS% -Url "%URL%"
