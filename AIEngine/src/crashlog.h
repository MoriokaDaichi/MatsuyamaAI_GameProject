#pragma once
#include <string>

// Crash reporting for the AI loop (Sprint 4): installs a top-level unhandled exception filter that writes a
// readable text report under reports/crash_<app>_<YYYYMMDD_HHMMSS>.txt (exception code, address, access violation
// details, registers, stack frames with module+offset). Works for both AIEngine.exe and AIEngineStudio.exe.
void installCrashHandler(const std::string& appName);

// Writes a plain text crash/diagnostic report (also used by --crash-test smoke tests). Returns the file path.
std::string writeCrashReport(const std::string& appName, const std::string& reason);

// Deliberately triggers an access violation to verify the crash handler wiring (--crash-test).
void triggerTestCrash();
