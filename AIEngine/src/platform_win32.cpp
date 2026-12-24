#include "platform_win32.h"

#include <filesystem>
#include <cstdio>

std::wstring exeDirWide() {
  wchar_t buf[MAX_PATH];
  DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
  if (n == 0) return L".";
  std::filesystem::path p(std::wstring(buf, n));
  return p.parent_path().wstring();
}

bool Window::create(const std::wstring& title, int width, int height, std::string& err) {
  width_ = width;
  height_ = height;
  quit_ = false;
  for (bool& k : keys_) k = false;
  mouseX_ = width / 2;
  mouseY_ = height / 2;
  clickX_ = width / 2;
  clickY_ = height / 2;
  mouseDown_ = false;
  mouseClicked_ = false;

  HINSTANCE hInst = GetModuleHandleW(nullptr);
  const wchar_t* cls = L"AIEngineWindowClass";

  WNDCLASSW wc{};
  wc.style = CS_HREDRAW | CS_VREDRAW;
  wc.lpfnWndProc = &Window::wndProc;
  wc.hInstance = hInst;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.lpszClassName = cls;
  RegisterClassW(&wc);  // fine if already registered

  const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
  RECT rc{0, 0, width, height};
  AdjustWindowRectEx(&rc, style, FALSE, 0);
  const int w = rc.right - rc.left;
  const int h = rc.bottom - rc.top;
  const int sw = GetSystemMetrics(SM_CXSCREEN);
  const int sh = GetSystemMetrics(SM_CYSCREEN);
  const int x = (sw - w) / 2;
  const int y = (sh - h) / 2;

  hwnd_ = CreateWindowExW(0, cls, title.c_str(), style, x, y, w, h, nullptr, nullptr, hInst, this);
  if (!hwnd_) {
    err = "CreateWindowExW failed (error " + std::to_string(GetLastError()) + ")";
    return false;
  }
  ShowWindow(hwnd_, SW_SHOW);
  UpdateWindow(hwnd_);
  return true;
}

void Window::destroy() {
  if (hwnd_) {
    DestroyWindow(hwnd_);
    hwnd_ = nullptr;
  }
}

bool Window::pump() {
  if (quit_) return false;
  MSG msg;
  while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
    if (msg.message == WM_QUIT) {
      quit_ = true;
      return false;
    }
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  return !quit_;
}

bool Window::keyDown(int vk) const {
  if (vk < 0 || vk > 255) return false;
  return keys_[vk];
}

LRESULT CALLBACK Window::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  Window* self = nullptr;
  if (msg == WM_NCCREATE) {
    CREATESTRUCTW* cs = (CREATESTRUCTW*)lp;
    self = (Window*)cs->lpCreateParams;
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)self);
    if (self) self->hwnd_ = hwnd;
  } else {
    self = (Window*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
  }
  if (!self) return DefWindowProcW(hwnd, msg, wp, lp);

  switch (msg) {
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
      if (wp < 256) self->keys_[wp] = true;
      break;
    case WM_KEYUP:
    case WM_SYSKEYUP:
      if (wp < 256) self->keys_[wp] = false;
      break;
    case WM_MOUSEMOVE:
      self->mouseX_ = static_cast<int>(static_cast<short>(LOWORD(lp)));
      self->mouseY_ = static_cast<int>(static_cast<short>(HIWORD(lp)));
      break;
    case WM_LBUTTONDOWN:
      self->mouseX_ = static_cast<int>(static_cast<short>(LOWORD(lp)));
      self->mouseY_ = static_cast<int>(static_cast<short>(HIWORD(lp)));
      self->mouseDown_ = true;
      self->mouseClicked_ = true;
      self->clickX_ = self->mouseX_;
      self->clickY_ = self->mouseY_;
      break;
    case WM_LBUTTONUP:
      self->mouseX_ = static_cast<int>(static_cast<short>(LOWORD(lp)));
      self->mouseY_ = static_cast<int>(static_cast<short>(HIWORD(lp)));
      self->mouseDown_ = false;
      break;
    case WM_KILLFOCUS:
      for (bool& k : self->keys_) k = false;
      self->mouseDown_ = false;
      self->mouseClicked_ = false;
      break;
    case WM_CLOSE:
      DestroyWindow(hwnd);
      return 0;
    case WM_DESTROY:
      self->hwnd_ = nullptr;
      self->quit_ = true;
      PostQuitMessage(0);
      return 0;
    default:
      break;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}
