#include "font_atlas.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cstring>

FontAtlas::~FontAtlas() { shutdown(); }

void FontAtlas::shutdown() {
  if (hdc_) {
    HDC dc = static_cast<HDC>(hdc_);
    if (oldBmp_) SelectObject(dc, static_cast<HGDIOBJ>(oldBmp_));
    if (font_) DeleteObject(static_cast<HFONT>(font_));
    DeleteDC(dc);
  }
  if (dib_) DeleteObject(static_cast<HBITMAP>(dib_));
  hdc_ = nullptr;
  dib_ = nullptr;
  oldBmp_ = nullptr;
  bits_ = nullptr;
  font_ = nullptr;
  fontPx_ = 0;
  initialized_ = false;
  glyphs_.clear();
  dirty_ = false;
}

void FontAtlas::init() {
  if (initialized_) return;
  rgba_.assign(static_cast<size_t>(kSize) * kSize * 4, 0);

  // Reserved opaque white block at the top-left (pixels 0..3 x 0..3) for solid rectangles and bars.
  for (int y = 0; y < 4; ++y) {
    for (int x = 0; x < 4; ++x) {
      uint8_t* p = &rgba_[(static_cast<size_t>(y) * kSize + x) * 4];
      p[0] = 255;
      p[1] = 255;
      p[2] = 255;
      p[3] = 255;
    }
  }

  HDC screen = GetDC(nullptr);
  HDC dc = CreateCompatibleDC(screen);
  ReleaseDC(nullptr, screen);
  if (!dc) return;

  BITMAPINFO bmi{};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biWidth = kSize;
  bmi.bmiHeader.biHeight = -kSize;  // top-down DIB
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;
  void* bits = nullptr;
  HBITMAP dib = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (!dib || !bits) {
    if (dib) DeleteObject(dib);
    DeleteDC(dc);
    return;
  }
  std::memset(bits, 0, static_cast<size_t>(kSize) * kSize * 4);
  HGDIOBJ oldBmp = SelectObject(dc, dib);
  SetBkMode(dc, TRANSPARENT);
  SetTextColor(dc, RGB(255, 255, 255));
  SetTextAlign(dc, TA_TOP | TA_LEFT);

  hdc_ = dc;
  dib_ = dib;
  oldBmp_ = oldBmp;
  bits_ = static_cast<uint8_t*>(bits);
  cursorX_ = 8;  // leave the 4x4 white block and a 4px gap free on the first row
  cursorY_ = 0;
  rowHeight_ = 0;
  initialized_ = true;
}

bool FontAtlas::ensureFont(int pixelSize) {
  pixelSize = std::clamp(pixelSize, 6, 256);
  if (font_ && fontPx_ == pixelSize) return true;
  HDC dc = static_cast<HDC>(hdc_);
  if (!dc) return false;
  if (font_) DeleteObject(static_cast<HFONT>(font_));
  font_ = nullptr;
  const wchar_t* faces[] = {L"Yu Gothic UI", L"Meiryo UI", L"Meiryo", L"MS Gothic", L"Segoe UI"};
  HFONT f = nullptr;
  for (const wchar_t* face : faces) {
    f = CreateFontW(-pixelSize, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                    CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, face);
    if (f) {
      HGDIOBJ prev = SelectObject(dc, f);
      TEXTMETRICW tm{};
      const bool ok = GetTextMetricsW(dc, &tm) != 0 && tm.tmHeight > 0;
      if (ok) {
        font_ = f;
        fontPx_ = pixelSize;
        lineHeight_ = tm.tmHeight + 1;
        return true;
      }
      SelectObject(dc, prev);
      DeleteObject(f);
      f = nullptr;
    }
  }
  return false;
}

const FontGlyph* FontAtlas::glyph(uint32_t codepoint, int pixelSize) {
  if (!initialized_) init();
  if (!initialized_) return nullptr;
  pixelSize = std::clamp(pixelSize, 6, 256);
  const uint64_t key = (static_cast<uint64_t>(codepoint) << 16) | static_cast<uint64_t>(pixelSize);
  const auto found = glyphs_.find(key);
  if (found != glyphs_.end()) return &found->second;
  if (codepoint == 0 || codepoint > 0xFFFFu) return nullptr;  // BMP only (HUD text is Japanese + ASCII)
  if (!ensureFont(pixelSize)) return nullptr;

  HDC dc = static_cast<HDC>(hdc_);
  const wchar_t ch = static_cast<wchar_t>(codepoint);
  SIZE sz{};
  if (!GetTextExtentPoint32W(dc, &ch, 1, &sz)) return nullptr;
  const int gw = std::max(1, static_cast<int>(sz.cx)) + 2;
  const int gh = lineHeight_ + 1;

  // Shelf packing.
  if (cursorX_ + gw > kSize) {
    cursorX_ = 0;
    cursorY_ += rowHeight_;
    rowHeight_ = 0;
  }
  if (cursorY_ + gh > kSize) return nullptr;  // atlas is full

  const int gx = cursorX_;
  const int gy = cursorY_;
  // Clear the glyph cell in the DIB (the GDI glyph is drawn white-on-black, then copied as coverage).
  for (int y = 0; y < gh; ++y) {
    std::memset(bits_ + (static_cast<size_t>(gy + y) * kSize + gx) * 4, 0, static_cast<size_t>(gw) * 4);
  }
  TextOutW(dc, gx + 1, gy, &ch, 1);

  for (int y = 0; y < gh; ++y) {
    const uint8_t* src = bits_ + (static_cast<size_t>(gy + y) * kSize + gx) * 4;
    for (int x = 0; x < gw; ++x) {
      const uint8_t coverage = std::max(src[x * 4], std::max(src[x * 4 + 1], src[x * 4 + 2]));
      uint8_t* dst = &rgba_[(static_cast<size_t>(gy + y) * kSize + (gx + x)) * 4];
      dst[0] = 255;
      dst[1] = 255;
      dst[2] = 255;
      dst[3] = coverage;
    }
  }

  FontGlyph g;
  g.x = gx;
  g.y = gy;
  g.w = gw;
  g.h = gh;
  g.u0 = static_cast<float>(gx) / static_cast<float>(kSize);
  g.v0 = static_cast<float>(gy) / static_cast<float>(kSize);
  g.u1 = static_cast<float>(gx + gw) / static_cast<float>(kSize);
  g.v1 = static_cast<float>(gy + gh) / static_cast<float>(kSize);
  g.advance = static_cast<float>(sz.cx);
  cursorX_ += gw;
  rowHeight_ = std::max(rowHeight_, gh);
  dirty_ = true;
  const auto inserted = glyphs_.emplace(key, g);
  return &inserted.first->second;
}
