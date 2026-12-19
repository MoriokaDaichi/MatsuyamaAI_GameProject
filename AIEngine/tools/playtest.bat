@echo off
setlocal
set "ROOT=%~dp0.."
set "EXE=%ROOT%\build\bin\AIEngine.exe"
if not exist "%EXE%" (
  echo [test] AIEngine.exe not found. Run tools\build.bat first.
  exit /b 1
)

echo [test] 1/3 headless greedy bot must clear the scene (expect PASS, exit 0)
"%EXE%" sim --bot greedy --report "%ROOT%\reports\sim_greedy.json" --log "%ROOT%\reports\sim_greedy.jsonl"
if errorlevel 1 (
  echo [test] FAIL: greedy bot did not pass
  exit /b 1
)

echo [test] 2/3 headless greedy bot must be deterministic (same stateHash)
"%EXE%" sim --bot greedy --report "%ROOT%\reports\sim_greedy_repeat.json" >nul
if errorlevel 1 exit /b 1
findstr /C:"\"stateHash\"" "%ROOT%\reports\sim_greedy.json" > "%TEMP%\aiengine_hash1.txt"
findstr /C:"\"stateHash\"" "%ROOT%\reports\sim_greedy_repeat.json" > "%TEMP%\aiengine_hash2.txt"
fc /b "%TEMP%\aiengine_hash1.txt" "%TEMP%\aiengine_hash2.txt" >nul
if errorlevel 1 (
  echo [test] FAIL: stateHash differs between two identical headless runs
  exit /b 1
)

echo [test] 3/3 idle bot must fail (negative control, expect FAIL, exit 1)
"%EXE%" sim --bot idle --frames 300 --report "%ROOT%\reports\sim_idle.json" >nul
if not errorlevel 1 (
  echo [test] FAIL: idle bot unexpectedly passed
  exit /b 1
)

echo [test] ALL OK
exit /b 0
