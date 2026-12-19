#include "crashlog.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdio>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace {

std::string& appNameStorage() {
  static std::string name = "AIEngine";
  return name;
}

thread_local bool t_inCrashHandler = false;

std::string timestampForFileName() {
  const std::time_t t = std::time(nullptr);
  std::tm tm{};
  localtime_s(&tm, &t);
  char buf[32];
  std::strftime(buf, sizeof(buf), "%Y%m%d_%H%M%S", &tm);
  return std::string(buf);
}

std::string timestampForReport() {
  const std::time_t t = std::time(nullptr);
  std::tm tm{};
  localtime_s(&tm, &t);
  char buf[40];
  std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm);
  return std::string(buf);
}

std::string moduleOffsetText(const void* address) {
  char buf[512];
  if (!address) return "(null)";
  HMODULE mod = nullptr;
  if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCSTR>(address), &mod) &&
      mod) {
    char path[MAX_PATH]{};
    const DWORD n = GetModuleFileNameA(mod, path, MAX_PATH);
    const std::string name = n > 0 ? std::filesystem::path(std::string(path, n)).filename().string() : "?";
    const uintptr_t base = reinterpret_cast<uintptr_t>(mod);
    const uintptr_t addr = reinterpret_cast<uintptr_t>(address);
    std::snprintf(buf, sizeof(buf), "%s+0x%llX (%p)", name.c_str(), static_cast<unsigned long long>(addr - base), address);
  } else {
    std::snprintf(buf, sizeof(buf), "0x%p", address);
  }
  return std::string(buf);
}

const char* exceptionName(DWORD code) {
  switch (code) {
    case EXCEPTION_ACCESS_VIOLATION: return "EXCEPTION_ACCESS_VIOLATION";
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "EXCEPTION_ARRAY_BOUNDS_EXCEEDED";
    case EXCEPTION_BREAKPOINT: return "EXCEPTION_BREAKPOINT";
    case EXCEPTION_ILLEGAL_INSTRUCTION: return "EXCEPTION_ILLEGAL_INSTRUCTION";
    case EXCEPTION_IN_PAGE_ERROR: return "EXCEPTION_IN_PAGE_ERROR";
    case EXCEPTION_INT_OVERFLOW: return "EXCEPTION_INT_OVERFLOW";
    case EXCEPTION_PRIV_INSTRUCTION: return "EXCEPTION_PRIV_INSTRUCTION";
    case EXCEPTION_STACK_OVERFLOW: return "EXCEPTION_STACK_OVERFLOW";
    case 0xE06D7363: return "C++ exception (0xE06D7363)";
    default: return "unknown";
  }
}

std::string writeReportText(const std::string& body) {
  namespace fs = std::filesystem;
  const std::string fname = "crash_" + appNameStorage() + "_" + timestampForFileName() + ".txt";
  std::error_code ec;
  fs::path dir = fs::current_path(ec) / "reports";
  fs::create_directories(dir, ec);
  fs::path full = dir / fname;
  {
    std::ofstream f(full, std::ios::binary | std::ios::trunc);
    if (f) {
      f << body;
      f.flush();
      if (f) return full.string();
    }
  }
  // Fallback next to the executable if the working directory is not writable.
  wchar_t exePath[MAX_PATH]{};
  const DWORD n = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
  if (n > 0) {
    fs::path exeDir = fs::path(std::wstring(exePath, n)).parent_path();
    fs::path alt = exeDir / "reports" / fname;
    fs::create_directories(alt.parent_path(), ec);
    std::ofstream f(alt, std::ios::binary | std::ios::trunc);
    if (f) {
      f << body;
      f.flush();
      if (f) {
        const std::string s = alt.string();
        return s;
      }
    }
  }
  return std::string();
}

std::string buildExceptionReport(EXCEPTION_POINTERS* ep) {
  std::ostringstream os;
  os << "AIEngine crash report\r\n";
  os << "app: " << appNameStorage() << "\r\n";
  os << "time: " << timestampForReport() << "\r\n";
  if (ep && ep->ExceptionRecord) {
    const EXCEPTION_RECORD* er = ep->ExceptionRecord;
    char codeBuf[32];
    std::snprintf(codeBuf, sizeof(codeBuf), "0x%08lX", static_cast<unsigned long>(er->ExceptionCode));
    os << "exception: " << codeBuf << " " << exceptionName(er->ExceptionCode) << "\r\n";
    os << "address: " << moduleOffsetText(er->ExceptionAddress) << "\r\n";
    if ((er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION || er->ExceptionCode == EXCEPTION_IN_PAGE_ERROR) &&
        er->NumberParameters >= 2) {
      const ULONG_PTR op = er->ExceptionInformation[0];
      const ULONG_PTR addr = er->ExceptionInformation[1];
      os << "fault: " << (op == 0 ? "read" : (op == 1 ? "write" : (op == 8 ? "execute" : "other"))) << " at 0x"
         << std::hex << addr << std::dec << "\r\n";
    }
  } else {
    os << "exception: (no exception record)\r\n";
  }
  if (ep && ep->ContextRecord) {
    const CONTEXT* c = ep->ContextRecord;
    os << "\r\n[registers]\r\n";
    os << "RIP=0x" << std::hex << c->Rip << "  RSP=0x" << c->Rsp << "  RBP=0x" << c->Rbp << "\r\n";
    os << "RAX=0x" << c->Rax << "  RBX=0x" << c->Rbx << "  RCX=0x" << c->Rcx << "  RDX=0x" << c->Rdx << "\r\n";
    os << "RSI=0x" << c->Rsi << "  RDI=0x" << c->Rdi << "  R8=0x" << c->R8 << "  R9=0x" << c->R9 << std::dec << "\r\n";
  }
  os << "\r\n[stack trace]\r\n";
  void* frames[40]{};
  const USHORT count = CaptureStackBackTrace(0, 40, frames, nullptr);
  for (USHORT i = 0; i < count; ++i) {
    os << "  #" << i << " " << moduleOffsetText(frames[i]) << "\r\n";
  }
  os << "\r\nhint: look up the module+offset in the matching .pdb / map file (e.g. with llvm-symbolizer or WinDbg) to\r\n";
  os << "resolve function names. If reports/ is writable this file was written automatically by the crash handler.\r\n";
  return os.str();
}

LONG WINAPI unhandledExceptionFilter(EXCEPTION_POINTERS* ep) {
  if (t_inCrashHandler) return EXCEPTION_EXECUTE_HANDLER;
  t_inCrashHandler = true;
  try {
    const std::string text = buildExceptionReport(ep);
    const std::string path = writeReportText(text);
    if (!path.empty()) {
      std::fprintf(stderr, "[crash] report written: %s\n", path.c_str());
      std::fflush(stderr);
      OutputDebugStringA(("[crash] report written: " + path + "\n").c_str());
    }
  } catch (...) {
  }
  t_inCrashHandler = false;
  return EXCEPTION_EXECUTE_HANDLER;
}

}  // namespace

void installCrashHandler(const std::string& appName) {
  if (!appName.empty()) appNameStorage() = appName;
  SetUnhandledExceptionFilter(unhandledExceptionFilter);
}

std::string writeCrashReport(const std::string& appName, const std::string& reason) {
  const std::string prev = appNameStorage();
  if (!appName.empty()) appNameStorage() = appName;
  std::ostringstream os;
  os << "AIEngine diagnostic report\r\n";
  os << "app: " << appNameStorage() << "\r\n";
  os << "time: " << timestampForReport() << "\r\n";
  os << "reason: " << reason << "\r\n";
  const std::string path = writeReportText(os.str());
  appNameStorage() = prev;
  return path;
}

void triggerTestCrash() {
  volatile int* p = nullptr;
  *p = 0x1234;
}
