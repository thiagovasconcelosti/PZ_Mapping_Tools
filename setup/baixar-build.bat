@echo off
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0baixar-build.ps1" %*
pause
