#pragma once
#include <windows.h>
#include <string>

// Thin Win32 window + keyboard state wrapper. No GUI editor, no frameworks.
class Window {
public:
  bool create(const std::wstring& title, int width, int height, std::string& err);
  void destroy();
  bool pump();  // returns false once the window has been closed
  bool keyDown(int vk) const;
  HWND hwnd() const { return hwnd_; }
  int width() const { return width_; }
  int height() const { return height_; }

private:
  HWND hwnd_ = nullptr;
  int width_ = 0;
  int height_ = 0;
  bool keys_[256]{};
  bool quit_ = false;
  static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
};

// Directory containing the running executable, without trailing separator.
std::wstring exeDirWide();
