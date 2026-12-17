@echo off
setlocal
set "ROOT=%~dp0.."
set "VS=C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VS%" (
  echo [build] vcvars64.bat not found at "%VS%"
  exit /b 1
)
call "%VS%" >nul
if errorlevel 1 exit /b 1
cmake -S "%ROOT%" -B "%ROOT%\build" -G Ninja -DCMAKE_BUILD_TYPE=Release >nul
if errorlevel 1 exit /b 1
cmake --build "%ROOT%\build"
if errorlevel 1 exit /b 1
echo [build] OK: %ROOT%\build\bin\AIEngine.exe
if exist "%ROOT%\build\bin\AIEngineStudio.exe" echo [build] OK: %ROOT%\build\bin\AIEngineStudio.exe
