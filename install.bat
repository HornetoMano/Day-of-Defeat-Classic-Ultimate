@echo off
REM Day of Defeat Classic Ultimate - instalador (Windows, dois cliques)
cd /d "%~dp0"
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0install.ps1" %*
if errorlevel 1 pause
