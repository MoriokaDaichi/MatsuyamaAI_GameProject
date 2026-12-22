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
  // Mouse state in client pixels (used for clicking HUD buttons in manual play).
  int mouseX() const { return mouseX_; }
  int mouseY() const { return mouseY_; }
  bool mouseDown() const { return mouseDown_; }
  // True after a left-button press until the consumer clears it (press edges arrive asynchronously between frames).
  bool mouseClicked() const { return mouseClicked_; }
  // Position of the most recent left-button press in client pixels (captured at WM_LBUTTONDOWN, so later mouse moves
  // do not shift the click target).
  int clickX() const { return clickX_; }
  int clickY() const { return clickY_; }
  void clearMouseClick() { mouseClicked_ = false; }
  HWND hwnd() const { return hwnd_; }
  int width() const { return width_; }
  int height() const { return height_; }

private:
  HWND hwnd_ = nullptr;
  int width_ = 0;
  int height_ = 0;
  bool keys_[256]{};
  bool quit_ = false;
  int mouseX_ = 0;
  int mouseY_ = 0;
  int clickX_ = 0;
  int clickY_ = 0;
  bool mouseDown_ = false;
  bool mouseClicked_ = false;
  static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
};

// Directory containing the running executable, without trailing separator.
std::wstring exeDirWide();
