@echo off
setlocal
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0portability_check.ps1"
if errorlevel 1 exit /b 1
