@echo off
setlocal
set "ROOT=%~dp0.."
if not exist "%ROOT%\build\bin\AIEngine.exe" (
  echo AIEngine.exe not found. Run tools\build.bat first.
  pause
  exit /b 1
)
echo AI bot is playing. A window will open and close by itself in about 11 seconds.
echo Screenshots: shots\demo   Report: reports\watch_report.json
"%ROOT%\build\bin\AIEngine.exe" watch --bot greedy --shots "%ROOT%\shots\demo" --shot-every 90 --report "%ROOT%\reports\watch_report.json" --log "%ROOT%\reports\watch_log.jsonl"
pause
