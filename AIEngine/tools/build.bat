@echo off
setlocal
set "ROOT=%~dp0.."

rem Locate vcvars64.bat from the machine's Visual Studio installation (any version/edition).
set "VCVARS="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" (
  for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
    if exist "%%i\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%%i\VC\Auxiliary\Build\vcvars64.bat"
  )
)
if not defined VCVARS (
  for %%v in (18 17) do (
    for %%e in (Community Professional Enterprise BuildTools) do (
      if not defined VCVARS if exist "%ProgramFiles%\Microsoft Visual Studio\%%v\%%e\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%ProgramFiles%\Microsoft Visual Studio\%%v\%%e\VC\Auxiliary\Build\vcvars64.bat"
    )
  )
)
if defined VCVARS (
  call "%VCVARS%" >nul
  if errorlevel 1 exit /b 1
) else (
  rem Fall back to tools already in PATH (e.g. running from a Developer Command Prompt).
  where cmake >nul 2>nul || (
    echo [build] Visual Studio C++ tools not found. Install Visual Studio with the "Desktop development with C++" workload.
    exit /b 1
  )
  where ninja >nul 2>nul || (
    echo [build] Ninja not found. Install the CMake tools component of Visual Studio, or run from a Developer Command Prompt.
    exit /b 1
  )
)
cmake -S "%ROOT%" -B "%ROOT%\build" -G Ninja -DCMAKE_BUILD_TYPE=Release >nul
if errorlevel 1 exit /b 1
cmake --build "%ROOT%\build"
if errorlevel 1 exit /b 1
echo [build] OK: %ROOT%\build\bin\AIEngine.exe
if exist "%ROOT%\build\bin\AIEngineStudio.exe" echo [build] OK: %ROOT%\build\bin\AIEngineStudio.exe
