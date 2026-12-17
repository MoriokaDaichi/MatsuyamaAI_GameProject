@echo off
rem Launch AIEngine Studio (native editor GUI) from the repository root so scenes/shaders resolve to the repo.
setlocal
cd /d "%~dp0.."
if not exist "build\bin\AIEngineStudio.exe" (
  echo AIEngineStudio.exe not found. Run tools\build.bat first.
  pause
  exit /b 1
)
start "" "build\bin\AIEngineStudio.exe" %*
